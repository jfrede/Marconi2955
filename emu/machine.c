/*
 * Marconi 2955 machine model.
 *
 * Memory map (Service Manual Fig. 36):
 *   0000-DFFF  program ROM
 *   E000-E7FF  off-board I/O
 *   E800-EFFF  on-board I/O; EC00-EC3F holds the instrument settings
 *   F000-F7FF  EEPROM (calibration and stores)
 *   F800-FFFF  RAM
 */
#include "machine.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "machine_internal.h"

#define TIMER_ARM2 0x22u
#define TIMER_POINT_GATE 0x12u /* data pointer to the register that holds the RF counter's gate */
#define RF_GATE_CYCLES 50000u /* without the real-time model every gate takes this long */

#define GPIB_DI 0x01u
#define GPIB_DO 0x02u
#define GPIB_ERR 0x04u /* a byte was lost: nobody listened, or it came outside a transfer */
#define GPIB_ADSC 0x01u
#define GPIB_REMC 0x02u
#define GPIB_REM 0x10u
#define GPIB_LOKC 0x04u
#define GPIB_LOK 0x20u
#define GPIB_SERVICE_REQUEST 0x40u
#define GPIB_AUX_RETURN_TO_LOCAL 0x05u
#define GPIB_AUX_STAY_LOCAL 0x0Du
#define GPIB_AUX_CHIP_RESET 0x02u
#define GPIB_MODE_TALK_ONLY 0x80u
#define GPIB_STATUS_TALK 0x02u
#define GPIB_STATUS_LISTEN 0x04u
#define GPIB_STATUS_CONTROLLER 0x80u
#define GPIB_BYTE_DELAY 400u
#define GPIB_UNTALK_DELAY 1500u /* from the end of a line until an AR488 takes the talk address away: 0.6 ms */

/* EE00 bit 7 is the line sync and paces screen writes: one line takes 64 us. */
#define SYNC_HALF_PERIOD 80u

/*
 * RF input model. E017 bit 4 swaps the sockets: set, the generator drives the BNC socket and
 * the N socket feeds the power meter and counter; clear, the other way round. The N socket has
 * a 20 dB pad. Assumed values: the counter needs 10 uW at the detector (1 mW at the N socket),
 * and the BNC input disconnects itself above 1 W (Service Manual: "about 1 W").
 */
#define BNC_TRIP_MW 1000.0
#define COUNTER_MIN_MW 0.01
#define POWER_VOLTS_FACTOR 6.052
#define MW_PER_VOLT_SQUARED 20.0

/*
 * AF input model. Counter 3 counts a clock during one period of the signal and the hardware
 * copies the count to the hold register at each period. The clock choice is assumed: the
 * fastest that keeps a period within 16 bits. The notch is assumed to be second order with
 * Q = 5, and the path behind it has 20 dB of gain.
 */
#define TIMER_SAVE 0xA0u           /* Am9513 command: save counters (bit mask in bits 4-0) */
#define TIMER_SAVE3 0x04u
#define COUNTER_MAX 65000.0
#define NOTCH_HZ 1000.0
#define NOTCH_Q 5.0
#define NOTCH_GAIN 10.0

typedef struct {
    double hz;
    uint8_t status;                /* EE00 bits 4-3 */
} counter_clock;

static uint8_t read_rows(const machine *m)
{
    uint8_t rows = 0xFF;
    if (m->key_row >= 0 && !(m->columns >> m->key_col & 1))
        rows &= (uint8_t)~(1u << m->key_row);
    return rows;
}

bool machine_bnc_tripped(const machine *m)
{
    return m->rf_model && m->rf_input_bnc && m->rf_input_mw > BNC_TRIP_MW;
}

/* Power reaching the detector: the measured socket's signal, after the N socket's pad. */
static double detector_mw(const machine *m)
{
    bool n_measures = (m->io[REG_ATTEN - IO_BASE] & ATTEN_N_MEASURES) != 0;

    if (!m->rf_model || m->rf_input_bnc == n_measures || machine_bnc_tripped(m))
        return 0.0;
    return m->rf_input_bnc ? m->rf_input_mw : m->rf_input_mw / N_PAD_FACTOR;
}

static bool rf_counting(const machine *m)
{
    if (!m->rf_model)
        return m->rf_present;
    return m->rf_hz != 0 && detector_mw(m) >= COUNTER_MIN_MW;
}

/*
 * The power meter: the detector scaled by three switches. One factor per switch fits all seven
 * range patterns the firmware uses, from 1 mV per count: E03B bits 7-6 (10: x1, 01: x2.5,
 * 00: x5), E006 bit 3 clear: x10, E017 bit 3 clear: x2. The firmware computes
 * P[mW] = 20 * (count * 6.052 * volts per count)^2 for the N socket; this is the inverse,
 * with ideal parts.
 */
double machine_power_counts(const machine *m, double mw)
{
    uint8_t coarse = m->io[REG_AF_FILTER - IO_BASE] & 0xC0u;
    double volts_per_count = 0.001 * (coarse == 0x40u ? 2.5 : (coarse == 0x00u ? 5.0 : 1.0));

    if (!(m->io[REG_RF_CONTROL - IO_BASE] & RF_CONTROL_POWER_RANGE))
        volts_per_count *= 10.0;
    if (!(m->io[REG_ATTEN - IO_BASE] & ATTEN_POWER_RANGE))
        volts_per_count *= 2.0;

    /* Volts as the firmware counts them: referred to the N socket, in front of its pad. */
    double volts = sqrt(mw * N_PAD_FACTOR / MW_PER_VOLT_SQUARED);
    return volts / (POWER_VOLTS_FACTOR * volts_per_count);
}

static uint8_t read_power_adc(const machine *m)
{
    double counts = machine_power_counts(m, detector_mw(m));
    return counts >= 255.0 ? 255 : (uint8_t)(counts + 0.5);
}

/*
 * The count is the frequency times the gate, over a prescaler that E006 bit 2 selects. Both
 * firmwares read the long fine gate (10000) as 1 Hz per count and the short fine (1000) and
 * coarse (4000, bit 2 clear) gates as 10 Hz per count; the real instrument shows the same.
 */
static uint64_t rf_count(const machine *m)
{
    bool fine = (m->io[REG_RF_CONTROL - IO_BASE] & RF_CONTROL_FINE) != 0;
    double hz_per_count = fine ? 1.0 : 10.0;

    if (m->rf_gate)
        hz_per_count = (fine ? 10000.0 : 40000.0) / m->rf_gate;
    return (uint64_t)(m->rf_hz / hz_per_count);
}

static bool af_edges(const machine *m)
{
    return m->af_counter_model && m->af_hz > 0.0 && m->af_volts >= AF_TRIGGER_MIN_VOLTS;
}

static counter_clock af_clock(const machine *m)
{
    static const counter_clock clocks[] = {{50e6, 0x18}, {5e6, 0x08}, {5e5, 0x00}};

    for (size_t i = 0; i + 1 < sizeof clocks / sizeof clocks[0]; i++)
        if (m->af_hz > 0.0 && clocks[i].hz / m->af_hz < COUNTER_MAX)
            return clocks[i];
    return clocks[sizeof clocks / sizeof clocks[0] - 1];
}

static uint16_t af_period_count(const machine *m)
{
    double count = af_clock(m).hz / m->af_hz;
    return count >= 65535.0 ? 65535 : (uint16_t)(count + 0.5);
}

/* The SAVE command copies the running count; the next period then replaces it. */
static void af_save(machine *m)
{
    if (!af_edges(m)) {
        m->timer_hold[3] = COUNTER_NO_EDGES;
        m->af_capture_at = 0;
        return;
    }
    double period = MACHINE_CPU_HZ / m->af_hz, now = (double)m->cpu.cycles;
    double phase = fmod(now, period) / period;
    uint16_t full = af_period_count(m);

    m->timer_hold[3] = (uint16_t)(3.0 + phase * (full - 4.0));
    m->af_capture_at = (uint64_t)((floor(now / period) + 1.0) * period);
}

static void af_capture(machine *m)
{
    if (!m->af_capture_at || m->cpu.cycles < m->af_capture_at)
        return;
    m->af_capture_at = 0;
    if (af_edges(m))
        m->timer_hold[3] = af_period_count(m);
}

uint8_t machine_sync_bit(const machine *m)
{
    return (m->cpu.cycles / SYNC_HALF_PERIOD) & 1 ? 0x80 : 0;
}

static uint8_t read_status(const machine *m)
{
    uint8_t value = (uint8_t)((m->status_in & 0x7F) | machine_sync_bit(m));
    if (m->af_counter_model)
        value = (uint8_t)((value & ~STATUS_AF_CLOCK) | (af_edges(m) ? af_clock(m).status : 0));
    if (m->overheat || machine_bnc_tripped(m))
        value |= STATUS_OVERLOAD;
    return value;
}

/*
 * Voltmeter front end: ten ranges selected by E03E bits 7, 1 and E03D bits 3, 2.
 * Each range gives volts per ADC count.
 */
double machine_volts_per_count(const machine *m)
{
    static const struct {
        uint8_t switches;
        double volts_per_count;
    } ranges[] = {
        {0x8E, 0.0005}, {0x8A, 0.001}, {0x86, 0.0025}, {0x8C, 0.005}, {0x88, 0.01},
        {0x84, 0.025}, {0x0C, 0.05}, {0x08, 0.1}, {0x04, 0.25}, {0x00, 0.5},
        {0x82, 0.005}, {0x80, 0.05}, /* the gains in front of the filters as in the ranges below */
        {0x0E, 0.005}, {0x0A, 0.01}, {0x06, 0.025}, {0x02, 0.05}, /* with the scope in mV per division */
    };
    uint8_t key = (uint8_t)((reg(m, REG_METER_RANGE) & 0x82u) | (reg(m, REG_METER_PATH) & 0x0Cu));

    for (size_t i = 0; i < sizeof ranges / sizeof ranges[0]; i++)
        if (ranges[i].switches == key)
            return ranges[i].volts_per_count;
    return 0.0;
}

/* E03D bit 0 inserts the notch filter; bit 1 connects the power meter instead, which takes its
 * reading from adc[2] unless the RF input is modelled. */
static uint8_t read_af_adc(const machine *m)
{
    uint8_t path = reg(m, REG_METER_PATH);
    double input = (path & 1u) ? m->af_notch_volts : m->af_volts;
    double volts_per_count = machine_volts_per_count(m);

    if (path & 2u)
        return m->rf_model ? read_power_adc(m) : m->adc[2];
    if (!m->af_model)
        return m->adc[2];
    if (volts_per_count <= 0.0)
        return 0;
    double counts = input / volts_per_count;
    return counts >= 255.0 ? 255 : (uint8_t)counts;
}

static uint8_t mem_read(void *ctx, uint16_t a)
{
    machine *m = ctx;
    if (m->watch_addr && a == m->watch_addr)
        m->watch_hits[m->cpu.pc]++;
    if (a < ROM_SIZE)
        return m->rom[a];
    if (a >= 0xF800)
        return m->ram[a - 0xF800];
    if (a >= 0xF000)
        return m->eeprom[a - 0xF000];
    m->io_reads[a - IO_BASE]++;
    if (m->rt.on) {
        uint8_t value;

        if (rt_read(m, a, &value))
            return value;
    }
    if (a == REG_ROWS)
        return read_rows(m);
    if (a == REG_CONTROL)
        return read_status(m);
    if (a >= REG_GPIB_SWITCH && a < REG_GPIB_DATA)
        return m->gpib_switches;
    if (a >= REG_ADC && a < REG_ADC + ADC_INPUTS)
        return m->adc_output;
    if (a == REG_TIMER_DATA) {
        uint16_t value = m->timer_hold[m->timer_group];
        uint8_t result = (uint8_t)(m->timer_high_byte ? value >> 8 : value);
        m->timer_high_byte = !m->timer_high_byte;
        return result;
    }
    if (a == REG_TIMER_CONTROL)
        return m->rf_gate_done ? TIMER_OUT2 : 0; /* other status bits are not modelled */
    if (a == REG_RF_DATA) {
        unsigned digit = m->io[REG_RF_SELECT - IO_BASE] >> 4;
        uint64_t count = rf_count(m);
        if (digit >= RF_DIGITS)
            return 0;
        while (digit--)
            count /= 10;
        return (uint8_t)(count % 10);
    }
    switch (a) {
    case REG_GPIB_DATA: {
        uint8_t value = 0xFF;
        if (m->gpib_in_pos < m->gpib_in_len) {
            value = m->gpib_in[m->gpib_in_pos++];
            if (m->gpib_in_pos < m->gpib_in_len)
                m->gpib_di_at = m->cpu.cycles + GPIB_BYTE_DELAY;
        }
        return value;
    }
    case REG_GPIB_ISR1: {
        uint8_t value = m->gpib_isr1;
        m->gpib_isr1 = 0;
        return value;
    }
    case REG_GPIB_ISR2: {
        uint8_t value = (uint8_t)(m->gpib_isr2 | (m->gpib_remote ? GPIB_REM : 0) | (m->gpib_lockout ? GPIB_LOK : 0));
        m->gpib_isr2 = 0;
        return value;
    }
    case REG_GPIB_ADDR:
        /* An 8291A shows talk-only mode in the bit that says controller in a uPD7210. */
        return m->gpib_addr_status | (m->gpib_8291a ? m->io[REG_GPIB_ADDR - IO_BASE] & GPIB_MODE_TALK_ONLY : 0);
    default:
        return m->io[a - IO_BASE];
    }
}

/* As a reset pulse: every interface function goes to its idle state, the controller and the remote state too, and the
 * status byte is cleared (uPD7210 data sheet). */
static void gpib_chip_reset(machine *m)
{
    m->gpib_addr_status = 0;
    m->gpib_isr1 = m->gpib_isr2 = 0;
    m->gpib_di_at = m->gpib_do_at = 0;
    m->gpib_remote = m->gpib_lockout = m->gpib_stay_local = false;
    m->io[REG_GPIB_STATUS_BYTE - IO_BASE] = 0;
}

static void mem_write(void *ctx, uint16_t a, uint8_t v)
{
    machine *m = ctx;
    if (a < ROM_SIZE) {
        m->rom_writes++;
        return;
    }
    if (a >= 0xF800) {
        m->ram[a - 0xF800] = v;
        return;
    }
    if (a >= 0xF000) {
        m->eeprom[a - 0xF000] = v;
        m->eeprom_writes++;
        return;
    }
    uint8_t before = m->io[a - IO_BASE];
    if (m->rt.on)
        rt_before_write(m, a);
    m->io_writes[a - IO_BASE]++;
    m->io[a - IO_BASE] = v;
    if (m->trace && !(a >= REG_CHAR && a <= REG_ADDRHI))
        fprintf(m->trace, "%llu %04X %04X %02X\n", (unsigned long long)m->cpu.cycles, m->cpu.pc, a, v);
    if (m->rt.on && rt_write(m, a, before))
        return;
    /* ADC0809: a write starts a conversion; the result stays until the next one. */
    if (a >= REG_ADC && a < REG_ADC + ADC_INPUTS)
        m->adc_output = a == REG_ADC + 2 ? read_af_adc(m) : m->adc[a - REG_ADC];
    switch (a) {
    case REG_COLS:
        m->columns = v;
        break;
    case REG_LEDS:
        m->leds = v;
        break;
    case REG_ADDRLO:
        m->screen_col = v;
        break;
    case REG_ADDRHI:
        m->screen_row = v;
        break;
    case REG_CHAR:
        if (m->screen_row < SCREEN_ROWS && m->screen_col < SCREEN_COLS)
            m->screen[m->screen_row][m->screen_col] = v;
        break;
    case REG_CONTROL:
        if (!(v & KEY_IRQ_CLEAR_BIT))
            m->key_irq = false;
        break;
    case REG_GPIB_DATA:
        /* Addressed, but the controller still holds ATN: the first byte of the transfer goes lost, because the
         * chip asks for one as soon as it may send, and that one takes its place. */
        if ((m->gpib_addr_status & GPIB_STATUS_TALK) && m->gpib_out_len == 0 && m->gpib_do_at) {
            m->gpib_isr1 |= GPIB_ERR;
            break;
        }
        /* After the end of a line the controller stops listening before it takes the talk address away. The chip
         * lets go of what it gets then and asks for more. */
        if (m->gpib_line_done || !(m->gpib_addr_status & GPIB_STATUS_TALK)) {
            m->gpib_isr1 |= GPIB_ERR | (m->gpib_addr_status & GPIB_STATUS_TALK ? GPIB_DO : 0u);
            break;
        }
        if (m->gpib_out_len < GPIB_BUFFER)
            m->gpib_out[m->gpib_out_len++] = v;
        if (v == '\n') {
            m->gpib_line_done = true;
            m->gpib_isr1 |= GPIB_DO; /* it asks for the next byte after the last one too */
        } else if (m->gpib_addr_status & GPIB_STATUS_TALK) {
            m->gpib_do_at = m->cpu.cycles + GPIB_BYTE_DELAY;
        }
        break;
    case REG_TIMER_DATA:
        if (m->timer_pointer == TIMER_POINT_GATE)
            m->rf_gate = m->timer_high_byte ? (uint16_t)((m->rf_gate & 0x00FFu) | v << 8)
                                            : (uint16_t)((m->rf_gate & 0xFF00u) | v);
        m->timer_high_byte = !m->timer_high_byte;
        break;
    case REG_TIMER_CONTROL:
        /* Commands 00h-1Fh load the data pointer; the low 3 bits select the counter. */
        if (v < 0x20)
            m->timer_pointer = v;
        if (v < 0x20 && (v & 7) >= 1 && (v & 7) <= 5) {
            m->timer_group = v & 7;
            m->timer_high_byte = false;
            if (m->timer_group == 3 && m->af_counter_model)
                af_capture(m);
        }
        if ((v & 0xE0u) == TIMER_SAVE && (v & TIMER_SAVE3) && m->af_counter_model)
            af_save(m);
        if (v == TIMER_ARM2) {
            m->rf_gate_done = false;
            m->rf_gate_at = m->cpu.cycles + RF_GATE_CYCLES;
        }
        break;
    case REG_GPIB_ISR1:
        m->gpib_imr1 = v;
        break;
    case REG_GPIB_ISR2:
        m->gpib_imr2 = v;
        break;
    case REG_GPIB_AUX:
        /* 05h clears rtl. Only the uPD7210 gives a pulse if it was clear already. */
        if ((v == GPIB_AUX_STAY_LOCAL || (v == GPIB_AUX_RETURN_TO_LOCAL && !m->gpib_8291a && !m->gpib_stay_local)) &&
            m->gpib_remote && !m->gpib_lockout) {
            m->gpib_remote = false;
            m->gpib_isr2 |= GPIB_REMC;
        }
        if (v == GPIB_AUX_STAY_LOCAL || v == GPIB_AUX_RETURN_TO_LOCAL)
            m->gpib_stay_local = v == GPIB_AUX_STAY_LOCAL;
        if (v == GPIB_AUX_CHIP_RESET)
            gpib_chip_reset(m);
        break;
    default:
        break;
    }
}

void machine_init(machine *m)
{
    memset(m, 0, sizeof *m);
    memset(m->io, 0xFF, sizeof m->io);
    memset(m->rom, 0xFF, sizeof m->rom);
    memset(m->eeprom, 0xFF, sizeof m->eeprom);
    memset(m->screen, ' ', sizeof m->screen);
    m->key_row = m->key_col = -1;
    m->status_in = 0x04; /* found by experiment: measurements run with bit 2 set, bits 0-1 clear */
    m->gpib_switches = (uint8_t)~6u; /* switches read inverted; this instrument is at address 6 */
    m->io[0xE04B - IO_BASE] = 0;     /* serial poll status */
    m->timer_hold[3] = 2;            /* the firmware reports 0.0 Hz when counter 3 stays at 2 */
    m->receiver_random = 2955u;      /* the same scatter in every run */
    m->cpu.read = mem_read;
    m->cpu.write = mem_write;
    m->cpu.ctx = m;
    cpu_reset(&m->cpu);
}

bool machine_load(const char *path, uint8_t *dst, size_t size, bool exact)
{
    FILE *f = fopen(path, "rb");
    size_t got;
    int extra;
    if (!f)
        return false;
    got = fread(dst, 1, size, f);
    extra = fgetc(f);
    fclose(f);
    return extra == EOF && (!exact || got == size);
}

/* Reads the text produced by the GPIB SV command: DU<addr>,<byte>,<byte>,... */
bool machine_load_settings(machine *m, const char *path)
{
    char line[512];
    FILE *f = fopen(path, "r");
    bool any = false;
    if (!f)
        return false;
    while (fgets(line, sizeof line, f)) {
        char *p = strstr(line, "DU"), *end;
        unsigned long addr;
        if (!p)
            continue;
        addr = strtoul(p + 2, &end, 10);
        while (*end == ',' && addr >= IO_BASE && addr < IO_BASE + IO_SIZE) {
            m->io[addr++ - IO_BASE] = (uint8_t)strtoul(end + 1, &end, 10);
            any = true;
        }
    }
    fclose(f);
    return any;
}

void machine_press_key(machine *m, int row, int col, uint64_t hold)
{
    if (m->rt.on) {
        rt_press_key(m, row, col, hold);
        return;
    }
    m->key_row = row;
    m->key_col = col;
    m->key_release = m->cpu.cycles + hold;
    m->key_irq = true;
}

void machine_knob(machine *m, int direction)
{
    m->cpu.sid = direction > 0;
    cpu_pulse_rst75(&m->cpu);
}

void machine_gpib_send(machine *m, const char *text)
{
    size_t len = strlen(text);
    if (len + 1 > GPIB_BUFFER || (m->gpib_addr_status & GPIB_STATUS_CONTROLLER))
        return;
    memcpy(m->gpib_in, text, len);
    m->gpib_in[len] = '\n';
    m->gpib_in_len = len + 1;
    m->gpib_in_pos = 0;
    m->gpib_addr_status = GPIB_STATUS_LISTEN;
    m->gpib_isr2 |= GPIB_ADSC;
    m->gpib_di_at = m->cpu.cycles + GPIB_BYTE_DELAY;
}

void machine_set_rf(machine *m, uint64_t hz, bool present)
{
    rt_before_input(m);
    m->rf_hz = hz;
    m->rf_present = present;
    m->rf_gate_done = present;
    rt_after_input(m);
}

void machine_set_rf_input(machine *m, uint64_t hz, double mw, bool bnc)
{
    rt_before_input(m);
    m->rf_model = true;
    m->rf_hz = hz;
    m->rf_input_mw = mw;
    m->rf_input_bnc = bnc;
    m->rf_gate_done = false; /* a new gate starts with the new signal */
    m->rf_gate_at = m->cpu.cycles + RF_GATE_CYCLES;
    rt_after_input(m);
}

void machine_set_af_volts(machine *m, double volts, double notch_volts)
{
    rt_before_input(m);
    m->af_model = true;
    m->af_follows_generator = false;
    m->af_volts = volts;
    m->af_notch_volts = notch_volts;
}

/* What the notch leaves of the tone, plus the noise and distortion that set the SINAD. */
double machine_notch_volts(double tone_volts, double hz, double rest_volts)
{
    double x = hz / NOTCH_HZ, a = 1.0 - x * x, b = x / NOTCH_Q;
    double tone = tone_volts * fabs(a) / sqrt(a * a + b * b);

    return NOTCH_GAIN * sqrt(tone * tone + rest_volts * rest_volts);
}

void machine_set_af_input(machine *m, double volts, double hz, double sinad_db)
{
    rt_before_input(m);
    m->af_model = true;
    m->af_counter_model = true;
    m->af_follows_generator = false;
    m->af_volts = volts;
    m->af_notch_volts = machine_notch_volts(volts, hz, volts / pow(10.0, sinad_db / 20.0));
    m->af_hz = hz;
    rt_after_input(m);
}

/* The simulated receiver. Noise and distortion are powers relative to the tone. */
#define RECEIVER_SINAD_LIMIT_DB 40.0
#define RECEIVER_REFERENCE_DB 12.0
#define SCATTER_MIN_DB 0.2   /* at a strong signal */
#define SCATTER_MAX_DB 2.7   /* at a weak one: from 5 dB SINAD down */
#define SCATTER_FROM_DB 25.0 /* below this SINAD the scatter grows */
#define SCATTER_OVER_DB 20.0 /* to its maximum over this many dB */
#define TWO_PI 6.283185307179586

static double uniform(machine *m)
{
    uint32_t x = m->receiver_random; /* xorshift32 */

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    m->receiver_random = x;
    return (x + 1.0) / 4294967297.0; /* never 0 or 1 */
}

static double gaussian(machine *m)
{
    return sqrt(-2.0 * log(uniform(m))) * cos(TWO_PI * uniform(m));
}

void machine_set_receiver(machine *m, const receiver_model *rx, double level_dbm, double tone_hz, bool modulated)
{
    double distortion = pow(10.0, -RECEIVER_SINAD_LIMIT_DB / 10.0);
    double noise_at_reference = 1.0 / (pow(10.0, RECEIVER_REFERENCE_DB / 10.0) - 1.0) - distortion;
    double noise = noise_at_reference * pow(10.0, -rx->slope * (level_dbm - rx->sens_dbm) / 10.0);
    double sinad = 10.0 * log10((1.0 + noise + distortion) / (noise + distortion));
    double weakness = (SCATTER_FROM_DB - sinad) / SCATTER_OVER_DB;
    double scatter = SCATTER_MIN_DB + (SCATTER_MAX_DB - SCATTER_MIN_DB) * fmin(1.0, fmax(0.0, weakness));
    double jitter = scatter * gaussian(m);

    if (modulated)
        machine_set_af_input(m, rx->af_volts, tone_hz, fmax(0.0, sinad + jitter));
    else /* the noise alone: the notch takes nothing away from it */
        machine_set_af_input(m, rx->af_volts * sqrt(noise + distortion) * pow(10.0, jitter / 20.0), 0.0, 0.0);
}

void machine_set_overheat(machine *m, bool hot)
{
    m->overheat = hot;
}

void machine_ideal_eeprom(machine *m)
{
    uint8_t *e = m->eeprom; /* index = address - F000h */

    memset(e + 0x68D, 0, 4);      /* no external attenuators */
    e[0x694] = 0;                 /* the N socket's pad: 20 dB */
    memset(e + 0x69C, 150, 0x1C); /* power, low bands: (150 + 250) / 400 = 1 */
    memset(e + 0x6B8, 0, 7);      /* PD, 10 Hz counter, SINAD, writes allowed, no test failures */
    memset(e + 0x6BF, 190, 22);   /* extra power correction: (190 + 810) / 1000 = 1 */
    e[0x6DF] = 0;                 /* PD/EMF choice offered */
    memset(e + 0x700, 0, 0x17);   /* level table offsets and DAC trims */
    e[0x7A8] = e[0x7A9] = 0;      /* no AF attenuator, no 600 ohm accessory */
    memset(e + 0x7AA, 100, 0x56); /* power, high bands: (100 + 100) / 200 = 1 */
}

void machine_gpib_take_control(machine *m)
{
    m->gpib_addr_status = GPIB_STATUS_CONTROLLER;
    m->gpib_isr2 |= GPIB_ADSC;
}

void machine_gpib_set_remote(machine *m, bool remote)
{
    m->gpib_remote = remote && !m->gpib_stay_local;
    m->gpib_isr2 |= GPIB_REMC;
}

void machine_gpib_set_lockout(machine *m, bool lockout)
{
    m->gpib_lockout = lockout;
    m->gpib_isr2 |= GPIB_LOKC;
}

uint8_t machine_gpib_serial_poll(machine *m)
{
    uint8_t status = m->io[REG_GPIB_STATUS_BYTE - IO_BASE];

    m->io[REG_GPIB_STATUS_BYTE - IO_BASE] = (uint8_t)(status & ~GPIB_SERVICE_REQUEST);
    return status;
}

static void gpib_tick(machine *m)
{
    uint64_t now = m->cpu.cycles;
    if (m->gpib_di_at && now >= m->gpib_di_at) {
        m->gpib_di_at = 0;
        m->gpib_isr1 |= GPIB_DI;
    }
    if (m->gpib_do_at && now >= m->gpib_do_at) {
        m->gpib_do_at = 0;
        m->gpib_isr1 |= GPIB_DO;
    }
    if (m->rf_gate_at && now >= m->rf_gate_at) {
        /* Without a signal the gate stays open (in the model), until one arrives. */
        m->rf_gate_done = rf_counting(m);
        if (m->rf_gate_done || !m->rf_model)
            m->rf_gate_at = 0;
    }
    m->cpu.line55 = (m->gpib_isr1 & m->gpib_imr1) || (m->gpib_isr2 & m->gpib_imr2);
}

void machine_tick(machine *m)
{
    gpib_tick(m);
    if (m->rt.on)
        rt_run(m);
}

void machine_run(machine *m, uint64_t cycles)
{
    uint64_t end = m->cpu.cycles + cycles;
    while (m->cpu.cycles < end && !m->cpu.bad_opcode) {
        if (m->key_row >= 0 && m->cpu.cycles >= m->key_release)
            m->key_row = m->key_col = -1;
        if (m->rt.on)
            rt_run_keys(m);
        m->cpu.line65 = m->key_irq;
        gpib_tick(m);
        cpu_step(&m->cpu);
    }
}

bool machine_run_to(machine *m, uint16_t pc, uint64_t max_cycles)
{
    uint64_t end = m->cpu.cycles + max_cycles;
    /* Step once first so that repeated calls advance past the same address. */
    machine_run(m, 1);
    while (m->cpu.pc != pc) {
        if (m->cpu.cycles >= end || m->cpu.bad_opcode)
            return false;
        machine_run(m, 1);
    }
    return true;
}

size_t machine_gpib_read_line(machine *m, uint64_t max_cycles)
{
    uint64_t end = m->cpu.cycles + max_cycles;

    m->gpib_out_len = 0;
    m->gpib_line_done = false;
    m->gpib_addr_status = GPIB_STATUS_TALK;
    m->gpib_isr2 |= GPIB_ADSC;
    m->gpib_do_at = m->cpu.cycles + GPIB_BYTE_DELAY;
    while (m->cpu.cycles < end && !m->gpib_line_done && !m->cpu.bad_opcode)
        machine_run(m, 100);
    machine_run(m, GPIB_UNTALK_DELAY);
    m->gpib_addr_status = 0;
    m->gpib_isr2 |= GPIB_ADSC;
    m->gpib_do_at = 0;
    machine_run(m, 20000);
    return m->gpib_out_len;
}

/*
 * Text approximation of the instrument's character set (Operation Manual p. 3-48).
 * Reverse-field letters are shown in lower case, reverse-field digits as plain digits.
 */
static int screen_glyph(uint8_t ch)
{
    switch (ch) {
    case 2: return '0';
    case 4: case 5: case 6: case 7: case 8: case 9: return '1' + (ch - 4);
    case 11: return '8';
    case 12: return '9';
    case 19: return '7';
    case 20: return '$';
    case 21: return '#';
    case 24: return '?';
    case 25: return '@';
    case 28: return '(';
    case 29: return '[';
    case 30: return ']';
    case 31: return ' ';
    case 33: return 's';
    case 34: return 'z';
    case 35: return '_';
    case 36: return 'u';
    case 38: return 'O';
    case 39: return 'm';
    case 40: return 'd';
    case 41: return 'k';
    case 42: return 'o';
    case 93: return ')';
    case 96: return '>';
    case 126: return 'v';
    case 127: return '^';
    default:
        break;
    }
    if (ch == 32 || ch == 37 || (ch >= 43 && ch <= 58) || (ch >= 65 && ch <= 90))
        return ch;
    if (ch >= 97 && ch <= 122)
        return ch;              /* reverse-field A-Z */
    if (ch >= 193 && ch <= 218)
        return ch - 128;        /* flashing A-Z */
    if ((ch >= 61 && ch <= 64) || (ch >= 91 && ch <= 95))
        return '+';             /* box characters */
    return '#';                 /* graphics, graticule and bar chart characters */
}

void machine_print_screen(const machine *m, FILE *out)
{
    for (int r = 0; r < SCREEN_ROWS; r++) {
        int last = SCREEN_COLS - 1;
        while (last >= 0 && m->screen[r][last] == ' ')
            last--;
        fprintf(out, "%2d|", r);
        for (int c = 0; c <= last; c++) {
            fputc(screen_glyph(m->screen[r][c]), out);
        }
        fputc('\n', out);
    }
}
