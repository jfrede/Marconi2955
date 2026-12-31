/*
 * Runs the firmware modules on the host against the emulator's register model.
 * Usage: test_fw [SCENARIO.scn REFERENCE.screen]
 * With a scenario, replays its key presses and knob steps and compares the
 * settings rows of the screen at every checkpoint with the stored reference.
 *
 * test_fw script EEPROM|- [SETTINGS] < SCRIPT plays an emulator script, see emu/main.c for the
 * commands. "-" starts with an empty EEPROM. TRACE=FILE in the environment records the I/O writes
 * as emu2955 --trace does, LEVEL_TRACE=1 prints what the level setting writes.
 *
 * Time: the tests and scripts from before the real-time model let no time pass in a bus access or a
 * wait, and 0.4 ms in each pass of the main loop. With the real-time model on, time passes as on the
 * RP2350 board, see "time" below; run_us then runs the main loop for a number of microseconds.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../adc.h"
#include "../../emu/machine.h"
#include "../../emu/script.h"
#include "../app.h"
#include "../format.h"
#include "../gpib.h"
#include "../hal.h"
#include "../nonvolatile.h"
#include "../help.h"
#include "../keys.h"
#include "../level.h"
#include "../level_table.h"
#include "../meter.h"
#include "../modulation.h"
#include "../overload.h"
#include "../readings.h"
#include "../regmenu.h"
#include "../regs.h"
#include "../response.h"
#include "../selftest.h"
#include "../screen.h"
#include "../sensitivity.h"
#include "../service.h"
#include "../settings.h"
#include "../synth.h"
#include "../afcounter.h"
#include "../tones.h"
#include "../params.h"
#include "../tx.h"

/* The tests read the screen memory of the machine: send what the firmware still holds back. */
#define machine_print_screen(machine, out) (screen_flush_all(), (machine_print_screen)(machine, out))

#define LINE_SIZE 64

static machine m;
static int failures;

/*
 * ---- time ------------------------------------------------------------------------------
 *
 * With the real-time model on, m.cpu.cycles is the time on the bus, and cpu_time is how far the
 * processor is. A write returns at once while the bus still works on it, until WRITE_QUEUE of them
 * wait; a read or a delay waits for the bus.
 */
#define BUS_CYCLE_T 9u     /* 3.6 us */
#define WRITE_QUEUE 3u
#define PASS_T 5u          /* what one pass of the main loop takes besides its bus cycles */
#define CLOCK_READ_T 1u    /* reading a clock; a loop that waits for a time ends */

static uint64_t cpu_time;

static uint64_t ticks(uint64_t us) { return us * MACHINE_CPU_HZ / 1000000u; }

static void wait_for_bus(void)
{
    cpu_time = m.cpu.cycles;
}

static void pass_time(uint64_t t)
{
    cpu_time += t;
    if (m.cpu.cycles < cpu_time)
        m.cpu.cycles = cpu_time;
}

static void bus_cycle(void)
{
    m.cpu.cycles += BUS_CYCLE_T;
    if (cpu_time + WRITE_QUEUE * BUS_CYCLE_T < m.cpu.cycles)
        cpu_time = m.cpu.cycles - WRITE_QUEUE * BUS_CYCLE_T;
}

/* The processor's clock in T-states. */
static uint64_t clock_now(void)
{
    if (!m.rt.on)
        return m.cpu.cycles;
    pass_time(CLOCK_READ_T);
    return cpu_time;
}

uint32_t hal_millis(void) { return (uint32_t)(clock_now() / (MACHINE_CPU_HZ / 1000u)); }

uint32_t hal_micros(void)
{
    if (!m.rt.on)
        m.cpu.cycles += CLOCK_READ_T;
    return (uint32_t)(clock_now() * 10u / (MACHINE_CPU_HZ / 100000u));
}

/* While set: the time from a change of the relay registers to the next start of the RF counter's
 * gate, and the counts read whose gate was open while a relay changed. */
static int watch_gate_after_relays;
static int64_t relay_written_us = -1;
static int64_t gate_after_relays_min_us;
static int gates_after_relays, gate_running, gate_spoiled, spoiled_counts_read;

/* While set, with the real-time model: the shortest time in us that a digit number of the RF counter stays before the
 * digit is read, that its clear pulse lasts, and that the strobe of the receiver's tuning lasts. */
static int watch_rf_lines;
static uint64_t rf_select_at, rf_strobe_at;
static unsigned digit_us_min, clear_us_min, strobe_us_min, digits_read, strobes;
static unsigned shorter(unsigned us, uint64_t since)
{
    unsigned now = (unsigned)((clock_now() - since) * 2u / 5u); /* T-states of 0.4 us */

    return now < us ? now : us;
}
static void note_rf_write(uint16_t addr, uint8_t value)
{
    if (addr == REG_RF_SELECT) {
        if (m.io[REG_RF_SELECT - IO_BASE] == 0xF0u && value != 0xF0u)
            clear_us_min = shorter(clear_us_min, rf_select_at);
        rf_select_at = clock_now();
    } else if (addr == REG_RF_CONTROL && ((value ^ m.io[REG_RF_CONTROL - IO_BASE]) & 1u)) {
        if (value & 1u)
            rf_strobe_at = clock_now();
        else
            strobe_us_min = shorter(strobe_us_min, rf_strobe_at);
        strobes++;
    }
}

/* While set, the GPIB option is not fitted and nothing drives the data lines when its chip is read. */
static int gpib_missing;

uint8_t hal_read(uint16_t addr)
{
    if (gpib_missing && addr >= 0xE048 && addr <= 0xE04F)
        return 0xFF;
    if (watch_rf_lines && addr == REG_RF_DATA) {
        digit_us_min = shorter(digit_us_min, rf_select_at);
        digits_read++;
    }
    if (watch_gate_after_relays && addr == REG_RF_DATA && gate_running) {
        spoiled_counts_read += gate_spoiled;
        gate_running = 0;
    }
    if (m.rt.on) {
        bus_cycle();
        wait_for_bus();
    }
    return m.cpu.read(&m, addr);
}

/* hal_screen.c, built under these names. Outside the real-time model the time stands still while the firmware reads,
 * so the sync bit never changes. */
void bus_screen_wait(void);
void bus_screen_done(void);

void hal_screen_wait(void)
{
    if (m.rt.on)
        bus_screen_wait();
}

void hal_screen_done(void)
{
    if (m.rt.on)
        bus_screen_done();
}

static int log_synth;
/* Synthesizer writes collected while capture_synth is set. */
static char synth_writes[2048];
static size_t synth_writes_len;
static int capture_synth;
/* With LEVEL_TRACE set, script mode prints what the level setting writes and waits, one per line,
 * to compare with the original's trace. */
static int level_trace;
static int last_aux = -1;
static void trace_level_write(uint16_t addr, uint8_t value)
{
    if (addr == REG_ATTEN || addr == REG_LEVEL_DAC_LOW || addr == REG_LEVEL_DAC_HIGH) {
        printf("%04X=%02X\n", addr, value);
    } else if (addr == REG_SYNTH_DATA && (value >> 7) != last_aux) {
        last_aux = value >> 7;
        printf("E001.7=%d\n", last_aux);
    }
}
/* Attenuator changes collected while capture_level is set: pads and socket (REG_ATTEN bits 7-4),
 * the 10 dB pad, DAC writes and their waits, not those for the dividers of the synthesizer. */
static char level_steps[512];
static size_t level_steps_len;
static int capture_level, loading_dividers;
static uint8_t captured_atten, captured_aux;
static void add_level_step(const char *text)
{
    if (level_steps_len + strlen(text) + 2 < sizeof level_steps)
        level_steps_len += (size_t)snprintf(level_steps + level_steps_len, sizeof level_steps - level_steps_len,
                                            "%s%s", level_steps_len ? " " : "", text);
}
static void capture_level_write(uint16_t addr, uint8_t value)
{
    char text[16];

    loading_dividers = addr == REG_SYNTH_DATA && (value >> 7) == captured_aux;
    if (addr == REG_ATTEN && (value & 0xF0u) != captured_atten) {
        captured_atten = value & 0xF0u;
        snprintf(text, sizeof text, "E017=%02X", captured_atten);
        add_level_step(text);
    } else if (addr == REG_SYNTH_DATA && (value >> 7) != captured_aux) {
        captured_aux = value >> 7;
        add_level_step(captured_aux ? "10dB-out" : "10dB-in");
    } else if (addr == REG_LEVEL_DAC_HIGH) {
        add_level_step("DAC");
    }
}
/* The 10 dB pad and the socket switch are relays, which may take 6 ms to operate (Teledyne 172). Until then the
 * pad counts as out here, and the socket that is left still has the generator. A pad that comes out and the
 * socket that gets the generator count at once, which gives the highest level. */
#define RELAY_US 6000u
/* The 40, 40 and 20 dB pads of the attenuator the instrument was built with have latching actuators: on one of them the
 * pads were in after 10 to 24 ms. Here they take longer; a solid-state attenuator takes no time. */
#define ACTUATOR_US 33000u
static uint32_t pad_left_us, socket_left_us, actuator_left_us[3];
static void note_relay_write(uint16_t addr, uint8_t value)
{
    if (addr == REG_ATTEN && ((value ^ m.io[REG_ATTEN - IO_BASE]) & 0x10u))
        socket_left_us = RELAY_US;
    for (unsigned i = 0; addr == REG_ATTEN && i < 3; i++) {
        if (!(value & (0x80u >> i)))
            actuator_left_us[i] = 0;
        else if (!(m.io[REG_ATTEN - IO_BASE] & (0x80u >> i)))
            actuator_left_us[i] = ACTUATOR_US;
    }
    if (addr == REG_SYNTH_DATA && (value & 0x80u))
        pad_left_us = 0;
    else if (addr == REG_SYNTH_DATA && (m.io[REG_SYNTH_DATA - IO_BASE] & 0x80u))
        pad_left_us = RELAY_US;
}
static uint32_t less(uint32_t left_us, uint32_t us) { return us < left_us ? left_us - us : 0; }
/* The generator's level at each socket after every write, while watch_peaks is set: 0.1 dB below
 * the top of the DAC, without the socket pads. Needs calibration data of zero. */
#define SOCKET_OFF (-10000)
static int watch_peaks;
static int socket_peak[2];
static int socket_level(int bnc)
{
    uint8_t atten = m.io[REG_ATTEN - IO_BASE], dac = m.io[REG_LEVEL_DAC_HIGH - IO_BASE];
    int fine = 0;

    for (unsigned i = 0; i < 3; i++)
        if (actuator_left_us[i])
            atten &= (uint8_t)~(0x80u >> i);
    if (((atten >> 4) & 1) != bnc && !socket_left_us)
        return SOCKET_OFF;
    while (fine < (int)LEVEL_TABLE_SIZE - 1 && level_table[fine] > dac)
        fine++;
    return -(fine + (atten & 0x80 ? 400 : 0) + (atten & 0x40 ? 400 : 0) + (atten & 0x20 ? 200 : 0)
             + ((m.io[REG_SYNTH_DATA - IO_BASE] & 0x80) || pad_left_us ? 0 : 100));
}
static void note_peaks(void)
{
    for (int bnc = 0; bnc < 2; bnc++)
        if (socket_level(bnc) > socket_peak[bnc])
            socket_peak[bnc] = socket_level(bnc);
}
static unsigned screen_char_writes; /* characters sent to the screen memory */


static void note_gate_after_relays(uint16_t addr, uint8_t value)
{
    int64_t now = (int64_t)(clock_now() * 10u / (MACHINE_CPU_HZ / 100000u));
    uint8_t old = m.io[addr - IO_BASE];

    if (((addr == REG_ATTEN || addr == REG_ROUTING) && old != value)
        || (addr == REG_RF_CONTROL && ((old ^ value) & 0x08u))) { /* the power range relay */
        relay_written_us = now;
        gate_spoiled |= gate_running;
    } else if (addr == REG_TIMER_CONTROL && value == 0xC2u) { /* disarm counter 2: a new start */
        gate_running = 0;
    } else if (addr == REG_TIMER_CONTROL && value == 0x22u) { /* arm counter 2 */
        gate_running = 1;
        gate_spoiled = 0;
        if (relay_written_us >= 0) {
            if (!gates_after_relays || now - relay_written_us < gate_after_relays_min_us)
                gate_after_relays_min_us = now - relay_written_us;
            gates_after_relays++;
            relay_written_us = -1;
        }
    }
}

static uint16_t last_written; /* the register written last */
static int calibration_locked; /* as the RP2350 board keeps it: see write_allowed there */

/* While 0 or more: that many writes to the EEPROM are left, and then the instrument has been switched off. */
static int eeprom_writes_left = -1;

void hal_poke(uint16_t addr, uint8_t value)
{
    if (eeprom_writes_left >= 0 && addr >= EEPROM_FIRST && addr <= EEPROM_LAST) {
        if (!eeprom_writes_left)
            return;
        eeprom_writes_left--;
    }
    if (calibration_locked && addr >= EEPROM_FIRST && addr <= EEPROM_LAST && !nonvolatile_user_data(addr))
        return;
    last_written = addr;
    if (watch_rf_lines)
        note_rf_write(addr, value);
    if (watch_gate_after_relays)
        note_gate_after_relays(addr, value);
    if (level_trace)
        trace_level_write(addr, value);
    if (capture_level)
        capture_level_write(addr, value);
    if (log_synth && (addr == REG_SYNTH_BAND || addr == REG_SYNTH_DATA))
        printf("%04X=%02X ", addr, value);
    if (capture_synth && (addr == REG_SYNTH_BAND || addr == REG_SYNTH_DATA) && synth_writes_len + 9 < sizeof synth_writes)
        synth_writes_len += (size_t)snprintf(synth_writes + synth_writes_len, sizeof synth_writes - synth_writes_len,
                                             "%04X=%02X ", addr, value);
    if (addr == REG_SCREEN_CHAR)
        screen_char_writes++;
    note_relay_write(addr, value);
    if (m.rt.on)
        bus_cycle();
    m.cpu.write(&m, addr, value);
    if (watch_peaks)
        note_peaks();
}
static void (*delay_hook)(void); /* runs once, at the next hal_delay_ms */

static void delay(uint32_t us)
{
    pad_left_us = less(pad_left_us, us);
    socket_left_us = less(socket_left_us, us);
    for (unsigned i = 0; i < 3; i++)
        actuator_left_us[i] = less(actuator_left_us[i], us);
    if (!m.rt.on)
        return;
    wait_for_bus();
    pass_time(ticks(us));
}

void hal_delay_ms(uint16_t ms)
{
    char text[16];

    delay(ms * 1000u);
    if (delay_hook) {
        void (*hook)(void) = delay_hook;

        delay_hook = 0;
        hook();
    }

    if (level_trace)
        printf("wait %u ms\n", ms);
    snprintf(text, sizeof text, "%ums", ms);
    if (capture_level && !loading_dividers)
        add_level_step(text);
}
static int watch_short_waits;      /* notes the shortest and longest hal_delay_us while set */
static uint16_t short_wait_min, short_wait_max;

void hal_delay_us(uint16_t us)
{
    char text[16];

    if (watch_short_waits) {
        if (!short_wait_min || us < short_wait_min)
            short_wait_min = us;
        if (us > short_wait_max)
            short_wait_max = us;
    }
    delay(us);
    if (level_trace)
        printf("wait %u us\n", us);
    snprintf(text, sizeof text, "%uus", us);
    /* Not the waits of the key scan, of the RF counter and of the receiver's tuning. */
    if (capture_level && !loading_dividers && last_written != REG_KEY_COLS && last_written != REG_RF_SELECT
        && last_written != REG_RF_CONTROL)
        add_level_step(text);
}

/* The serial port: what the host sends waits in serial_in, what the instrument sends collects in
 * serial_out. */
#define SERIAL_SIZE 4096
static struct {
    uint16_t session, openings;
    char in[SERIAL_SIZE];
    size_t in_len, in_pos;
    char out[SERIAL_SIZE];
    size_t out_len;
    uint16_t room; /* bytes the host takes per call; 0 for no limit */
    const char *stream; /* sent over and over without a pause, 0.1 ms per byte */
    size_t streamed, stream_limit;
} serial;
static uint8_t debug_output_on;

int16_t hal_serial_read(void)
{
    if (serial.stream && serial.streamed < serial.stream_limit) {
        m.cpu.cycles += MACHINE_CPU_HZ / 10000u;
        return (uint8_t)serial.stream[serial.streamed++ % strlen(serial.stream)];
    }
    return serial.in_pos < serial.in_len ? (uint8_t)serial.in[serial.in_pos++] : -1;
}

uint16_t hal_serial_write(const uint8_t *data, uint16_t length)
{
    if (serial.room && length > serial.room)
        length = serial.room;
    if (length > SERIAL_SIZE - 1 - serial.out_len)
        length = (uint16_t)(SERIAL_SIZE - 1 - serial.out_len);
    memcpy(serial.out + serial.out_len, data, length);
    serial.out_len += length;
    serial.out[serial.out_len] = 0;
    return length;
}

uint16_t hal_serial_session(void) { return serial.session; }
/* As the RP2350 board does, what the last program sent is dropped when the next one opens the port. */
static void serial_open(void)
{
    serial.session = ++serial.openings;
    serial.in_len = serial.in_pos = 0;
}
static void serial_close(void) { serial.session = 0; }
void hal_debug_output(uint8_t on) { debug_output_on = on; }

/* The debug messages while they are on, for the tests to look at. */
static char debug_text[2048];

void hal_debug(const char *format, ...)
{
    size_t used = strlen(debug_text);
    va_list args;

    if (!debug_output_on || used + 1 >= sizeof debug_text)
        return;
    va_start(args, format);
    vsnprintf(debug_text + used, sizeof debug_text - used, format, args);
    va_end(args);
}

/* The store of the board (the last flash sector on the RP2350): an array, erased at the start of main. A test
 * can make the next write fail. */
static uint8_t store[HAL_STORE_SIZE];
static int store_writes, store_write_fails;

void hal_store_read(uint16_t offset, uint8_t *data, uint16_t length)
{
    memcpy(data, store + offset, length);
}

uint8_t hal_store_write(const uint8_t *data, uint16_t length)
{
    store_writes++;
    if (store_write_fails) {
        store_write_fails--;
        return 0;
    }
    memset(store, 0xFF, sizeof store);
    if (length)
        memcpy(store, data, length);
    return 1;
}

/* No boot loader here: note the call and what the instrument showed at that moment. */
static int boot_loader_calls;
static uint8_t boot_loader_atten;
static int boot_loader_notice;
void hal_boot_loader(void)
{
    boot_loader_calls++;
    boot_loader_atten = m.io[REG_ATTEN - IO_BASE];
    boot_loader_notice = !memcmp(&m.screen[2][12], "firmware update", 15);
}

/* The watchdog of the board, which stops the test here instead of starting the firmware again. The main loop and a
 * GPIB line in it must give their signs of life in half of its time: a fault in the instrument takes time as well. */
static uint64_t alive_at, longest_gap;
static uint8_t watched, restarted_after_hang;

void hal_alive(void)
{
    uint64_t gap = m.cpu.cycles - alive_at;

    alive_at = m.cpu.cycles;
    if (!watched)
        return;
    if (gap > longest_gap)
        longest_gap = gap;
    if (gap > ticks(HAL_HANG_MS * 1000u / 2u)) {
        printf("FAIL: no sign of life for %.1f s\n", (double)gap / MACHINE_CPU_HZ);
        failures++;
    }
}

uint8_t hal_restarted_after_hang(void) { return restarted_after_hang; }

/* The steps of the VARIABLE control that have come in; the interrupt of the board counts them. */
static int32_t knob_pending;

/* One pass of the main loop in target_rp2350/main.c, at its speed. */
static void main_loop_pass(void)
{
    hal_alive();
    watched = 1;
    app_poll();
    uint8_t code = keys_poll(m.key_irq);

    if (code)
        app_key(code);
    if (knob_pending) {
        int32_t steps = knob_pending;

        knob_pending = 0;
        app_knob_steps(steps);
    }
    screen_flush();
    pass_time(PASS_T);
    machine_tick(&m);
    hal_alive();
    watched = 0;
}

/* These run the main loop for a time. They need the real-time model. */
static void run_cycles(uint64_t cycles)
{
    uint64_t end = m.cpu.cycles + cycles;

    while (m.cpu.cycles < end)
        main_loop_pass();
}

static void run_us(uint64_t us) { run_cycles(ticks(us)); }

/* Without the real-time model the RF counter's gate, which runs on the CPU clock, ends with the pass. */
static void poll_all(void)
{
    if (m.rt.on) {
        main_loop_pass();
        return;
    }
    app_poll();
    screen_flush_all();
    if (m.rf_gate_at)
        m.rf_gate_at = m.cpu.cycles; /* the gate ends at the next tick */
    /* Whatever the emulator would have timed since the last poll. */
    m.cpu.cycles += MACHINE_CPU_HZ / 2500u;
    machine_tick(&m);
}

/* Settings may be written to the EEPROM, calibration data must not. */
static void test_nonvolatile_ranges(void)
{
    static const uint16_t calibration[] = {0xF681, 0xF694, 0xF69C, 0xF6B7, 0xF6BF, 0xF6DC, 0xF6DF, 0xF700, 0xF70C, 0xF717,
                                           0xF723, 0xF74A, 0xF77A, 0xF7A6, 0xF7AA, 0xF7FF};
    static const uint16_t settings[] = {PARAM_LEVEL_EMF, PARAM_COUNTER_FINE, PARAM_SN_DEFAULT, PARAM_STORE_DISABLE,
                                        PARAM_AF_ATTENUATOR, PARAM_AF_600_OHM, PARAM_EXT_ATTEN_N,
                                        PARAM_EXT_ATTEN_BNC + 1u, PARAM_AF_ATTEN_VALUE + 1u, PARAM_POWER_ON_RECALL,
                                        0xEC00, 0xEC3F, 0xF000, 0xF000 + SETTINGS_SLOT_LAST * 45u - 1u, 0xF6BE, 0xF6FF};
    int writable = 0;

    for (size_t i = 0; i < sizeof calibration / sizeof calibration[0]; i++)
        if (nonvolatile_user_data(calibration[i])) {
            printf("FAIL: calibration data at %04X may be written\n", calibration[i]);
            failures++;
        }
    for (size_t i = 0; i < sizeof settings / sizeof settings[0]; i++)
        if (!nonvolatile_user_data(settings[i])) {
            printf("FAIL: the setting at %04X cannot be written\n", settings[i]);
            failures++;
        }
    for (uint32_t addr = EEPROM_FIRST; addr <= EEPROM_LAST; addr++)
        writable += nonvolatile_user_data((uint16_t)addr);
    if (writable != 37 * 45 + 7 + 7 + 32 + 2) {
        printf("FAIL: %d bytes of the EEPROM may be written\n", writable);
        failures++;
    }
}

static void test_keys(void)
{
    if (keys_scan() != 0) {
        puts("FAIL: key reported with none held");
        failures++;
    }
    for (int row = 0; row < 8; row++) {
        for (int col = 0; col < 8; col++) {
            m.key_row = row;
            m.key_col = col;
            uint8_t code = keys_scan();
            if (code != KEY_CODE(row, col)) {
                printf("FAIL: key %d,%d returned %u\n", row, col, code);
                failures++;
            }
        }
    }
    m.key_row = m.key_col = -1;
}

/* Presses a key and checks the LEDs after the next main loop pass. Expected values are those of the
 * original firmware in the emulator, except that RX and TX share the choice of the socket. */
static void check_leds_after(int row, int col, uint8_t expected, const char *what)
{
    if (row >= 0)
        app_key(KEY_CODE(row, col));
    poll_all();
    if (m.leds != expected) {
        printf("FAIL: LEDs %s: %02X, expected %02X\n", what, m.leds, expected);
        failures++;
    }
}

static void test_leds(void)
{
    check_leds_after(-1, 0, 0x30, "RX at start (FM, N socket)");
    check_leds_after(1, 6, 0x28, "RX after SELECT (BNC socket)");
    check_leds_after(0, 0, 0x28, "TX (FM, the socket of RX)");
    check_leds_after(4, 5, 0x48, "TX after PM");
    check_leds_after(7, 5, 0x88, "TX after AM");
    check_leds_after(1, 6, 0x90, "TX after SELECT");
    check_leds_after(6, 0, 0x30, "back to RX, the socket of TX");
    check_leds_after(0, 1, 0x10, "AUDIO TEST (modulation LEDs off)");
    check_leds_after(6, 0, 0x30, "RX after AUDIO TEST");
    check_leds_after(7, 0, 0x38, "DUPLEX two port");
    check_leds_after(1, 6, 0x30, "DUPLEX one port");
    check_leds_after(4, 5, 0x50, "DUPLEX after the PM key");
    check_leds_after(3, 0, 0x50, "TONES");
    check_leds_after(3, 0, 0x50, "TONES again");
}

/* Presses a key and checks the generator modulation: the fixed 1 kHz source level, the
 * modulation bits of the routing register (with the band bits of 300 MHz) and the output mode.
 * Checked before the main loop runs, because an S/N measurement switches the output off for a while;
 * after a key that changes nothing the output mode is not checked (ANY). */
#define ANY 0xFFu
static void check_modulation_after(int row, int col, uint8_t level, uint8_t routing, uint8_t output,
                                   const char *what)
{
    app_key(KEY_CODE(row, col));
    uint8_t got_level = m.io[REG_MOD_LEVEL - IO_BASE];
    uint8_t got_routing = m.io[REG_ROUTING - IO_BASE] & 0x0Fu;
    uint8_t got_output = m.io[REG_LEVEL_DAC_LOW - IO_BASE] & 0x0Fu;
    if (got_level != level || got_routing != routing || (output != ANY && got_output != output)) {
        printf("FAIL: modulation %s: %02X %X %X, expected %02X %X %X\n", what, got_level, got_routing,
               got_output, level, routing, output);
        failures++;
    }
    poll_all();
}

/* Values from the original firmware for the same settings typed by hand. */
static void test_mod_presets(void)
{
    check_modulation_after(4, 5, 0x8C, 0x6, 4, "PM key: 1 kHz, 3.5 rad");
    check_modulation_after(7, 5, 0x80, 0xB, 3, "AM key: 1 kHz, 50 %");
    app_key(KEY_MOD_ON_OFF);
    check_modulation_after(6, 5, 0x8C, 0xA, 4, "FM key after MOD OFF: 1 kHz, 3.5 kHz, on again");
    app_key(KEY_SET_MOD);
    app_key(KEY_LEVEL);
    check_modulation_after(7, 5, 0x8C, 0xA, ANY, "AM key in SET MOD LEVEL without entry");
    app_key(KEY_2);
    check_modulation_after(4, 5, 0x50, 0x6, 4, "2 PM in SET MOD LEVEL");
    check_modulation_after(6, 5, 0x50, 0x6, ANY, "FM key in SET MOD LEVEL without entry");
    app_key(KEY_RF_GEN);
    check_modulation_after(6, 5, 0x8C, 0xA, 4, "FM key with RF GEN selected");
}

static void read_screen_lines(FILE *f, char lines[][LINE_SIZE], int count);

/* Checks whether a screen row, as the emulator prints it, contains the text. */
static void check_row_has(int row, const char *text, int wanted, const char *what)
{
    char rows[SCREEN_ROWS][LINE_SIZE];
    FILE *tmp = tmpfile();

    machine_print_screen(&m, tmp);
    rewind(tmp);
    read_screen_lines(tmp, rows, SCREEN_ROWS);
    fclose(tmp);
    if ((strstr(rows[row], text) != NULL) != (wanted != 0)) {
        printf("FAIL: %s: row %d is '%s', %s '%s'\n", what, row, rows[row],
               wanted ? "expected" : "unexpected", text);
        failures++;
    }
}

static void check_row(int row, const char *text, const char *what)
{
    check_row_has(row, text, 1, what);
}

static void check_value(long got, long expected, const char *what)
{
    if (got != expected) {
        printf("FAIL: %s: %ld, expected %ld\n", what, got, expected);
        failures++;
    }
}

static void check_text(const char *got, const char *expected, const char *what)
{
    if (strcmp(got, expected)) {
        printf("FAIL: %s: '%s', expected '%s'\n", what, got, expected);
        failures++;
    }
}

static void press(const uint8_t *codes, size_t count)
{
    for (size_t i = 0; i < count; i++)
        app_key(codes[i]);
}

#define PRESS(...) press((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

/* The AF GEN ATTEN accessory on CHANGE PARAMETERS page 2: set like the external attenuators,
 * F7A8 keeps the original's on/off meaning and F691 holds the value. */
static void test_af_attenuator(void)
{
    m.eeprom[0x7A8] = m.eeprom[0x7A9] = 0;
    PRESS(KEY_HOLD_DISPLAY, KEY_RX, KEY_HELP, KEY_BAR_CHART, KEY_SCOPE); /* HOLD closes the TONES menu */
    check_row(5, "AF 600O dBm ACCESSORY", "page 2 first label"); /* the emulator prints the omega as O */
    check_row(9, "OFF", "AF attenuator at start");

    PRESS(KEY_DUPLEX, KEY_6, KEY_DB);
    check_row(9, "6.0dB", "AF attenuator typed");
    check_value(m.eeprom[0x7A8], 1, "F7A8 after 6 dB");
    check_value(m.eeprom[0x691] | m.eeprom[0x692] << 8, 60, "F691 after 6 dB");

    PRESS(KEY_DUPLEX);
    app_knob(1);
    app_knob(-1);
    app_knob(-1);
    PRESS(KEY_DB);
    check_row(9, "4.0dB", "AF attenuator set with the knob");

    /* 100 mV after 20 dB: the generator makes 1 V. */
    PRESS(KEY_DUPLEX, KEY_2, KEY_0, KEY_DB, KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY);
    PRESS(KEY_TX, KEY_AF_GEN, KEY_LEVEL, KEY_1, KEY_0, KEY_0, KEY_KHZ);
    poll_all();
    check_value(tx_duplex_af_level(), 10000, "generator level for 100 mV after 20 dB");
    check_row(14, "a", "AF attenuator mark"); /* the selected level itself is in reverse field */
    check_text(readings_get(READING_AF_GEN_LEVEL), "100.0mV", "AF level shown after 20 dB");

    /* Below 1 mV the level is typed and shown in uV, the increment too. */
    PRESS(KEY_5, KEY_0, KEY_0, KEY_HZ);
    poll_all();
    check_value(tx_duplex_af_level(), 50, "generator level for 500 uV after 20 dB");
    check_text(readings_get(READING_AF_GEN_LEVEL), "500.0uV", "500 uV shown after 20 dB");
    PRESS(KEY_DELTA_INCR, KEY_1, KEY_0, KEY_0, KEY_HZ);
    char inc[16];
    tx_format_af_level_inc(inc);
    check_text(inc, "100.0uV", "level increment after 20 dB");
    PRESS(KEY_LEVEL_UP);
    poll_all();
    check_text(readings_get(READING_AF_GEN_LEVEL), "600.0uV", "500 uV one increment up");

    /* At most 30 dB after AF GEN: 40 is refused and stays typed, the knob stops at 30. */
    PRESS(KEY_HELP, KEY_BAR_CHART, KEY_SCOPE, KEY_DUPLEX, KEY_4, KEY_0, KEY_DB);
    check_value(tx_af_attenuator(), 200, "AF attenuator after 40 dB was refused");
    PRESS(KEY_DELETE, KEY_DELETE, KEY_2, KEY_9, KEY_DB, KEY_DUPLEX);
    app_knob(1);
    app_knob(1);
    app_knob(1);
    PRESS(KEY_DB);
    check_value(tx_af_attenuator(), 300, "AF attenuator knob stops at 30 dB");
    PRESS(KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY);

    /* The screen shows what really leaves: 5 mV needs 158.1 mV, the DAC makes 158 mV. */
    PRESS(KEY_LEVEL, KEY_5, KEY_KHZ);
    poll_all();
    check_value(tx_duplex_af_level(), 1581, "generator level for 5 mV after 30 dB");
    check_text(readings_get(READING_AF_GEN_LEVEL), "5.0mV", "5 mV shown after 30 dB");
    /* 15 uV needs 0.5 mV; the DAC's smallest step of 1 mV gives 31.6 uV. */
    PRESS(KEY_1, KEY_5, KEY_HZ);
    poll_all();
    check_value(tx_duplex_af_level(), 5, "generator level for 15 uV after 30 dB");
    check_text(readings_get(READING_AF_GEN_LEVEL), "31.6uV", "15 uV shown as it leaves after 30 dB");

    PRESS(KEY_HELP, KEY_BAR_CHART, KEY_SCOPE, KEY_DUPLEX, KEY_0, KEY_DB);
    check_row(9, "OFF", "AF attenuator off");
    check_value(m.eeprom[0x7A8], 0, "F7A8 after OFF");

    /* An EEPROM set up by the original firmware: only the flag. */
    m.eeprom[0x7A8] = 1;
    m.eeprom[0x691] = m.eeprom[0x692] = 0;
    check_value(tx_af_attenuator(), 200, "flag alone means the original 20 dB");
    m.eeprom[0x7A8] = m.eeprom[0x691] = m.eeprom[0x692] = 0xFF;
    check_value(tx_af_attenuator(), 0, "an empty EEPROM means no AF attenuator");
    m.eeprom[0x691] = 0x2D;
    m.eeprom[0x692] = 0x01;
    check_value(tx_af_attenuator(), 0, "30.1 dB is out of range, so no AF attenuator");
    m.eeprom[0x691] = 0x2C;
    check_value(tx_af_attenuator(), 300, "30.0 dB is the most");
    m.eeprom[0x7A8] = 0;
    PRESS(KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY, KEY_RX);
    poll_all();
}

/* STORE FUNCTION cycles ON, OFF, RECALL; RECALL starts with the last session after power-on. */
static void test_power_on_recall(void)
{
    char before[24];

    m.eeprom[0x6BB] = 0;
    m.eeprom[0x693] = 0;
    PRESS(KEY_HELP, KEY_BAR_CHART);
    check_row(9, "ON", "STORE FUNCTION at start");
    PRESS(KEY_DUPLEX);
    check_row(9, "OFF", "STORE FUNCTION after one press");
    check_value(m.eeprom[0x6BB], 1, "F6BB in OFF");
    PRESS(KEY_DUPLEX);
    check_row(9, "RECALL", "STORE FUNCTION after two presses");
    check_value(m.eeprom[0x6BB], 0, "F6BB in RECALL");
    check_value(m.eeprom[0x693], 1, "F693 in RECALL");
    PRESS(KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY);

    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_5, KEY_MHZ);
    poll_all();
    snprintf(before, sizeof before, "%s", readings_get(READING_GEN_FREQ));
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_FREQ), before, "RF frequency after power-on with RECALL");

    PRESS(KEY_HELP, KEY_BAR_CHART, KEY_DUPLEX);
    check_row(9, "ON", "STORE FUNCTION after three presses");
    check_value(m.eeprom[0x693], 0, "F693 back in ON");
    PRESS(KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY);
    app_power_on();
    poll_all();
    if (!strcmp(readings_get(READING_GEN_FREQ), before)) {
        printf("FAIL: power-on with STORE ON kept %s instead of the default\n", before);
        failures++;
    }
}

static bool row_has(int row, const char *text)
{
    char rows[SCREEN_ROWS][LINE_SIZE];
    FILE *tmp = tmpfile();

    machine_print_screen(&m, tmp);
    rewind(tmp);
    read_screen_lines(tmp, rows, SCREEN_ROWS);
    fclose(tmp);
    return strstr(rows[row], text) != NULL;
}

/* FREQ and LEVEL step keys without an increment: amateur bands and S steps. */
static void test_band_and_s_steps(void)
{
    app_init();
    poll_all();

    /* Receiver test, from 300 MHz: the middle of each band, no further than the list goes. */
    PRESS(KEY_FREQ_UP);
    check_text(readings_get(READING_GEN_FREQ), "435.00000MHz", "FREQ up from 300 MHz");
    check_row(3, "|           70CM", "band below the generator frequency");
    PRESS(KEY_FREQ_UP);
    check_text(readings_get(READING_GEN_FREQ), "435.00000MHz", "FREQ up above the last band");
    PRESS(KEY_FREQ_DOWN, KEY_FREQ_DOWN);
    check_text(readings_get(READING_GEN_FREQ), "70.25000MHz", "FREQ down twice from 70 cm");
    check_row(3, "4M", "band 4 m");
    for (int i = 0; i < 20; i++)
        PRESS(KEY_FREQ_DOWN);
    check_text(readings_get(READING_GEN_FREQ), "1.90500MHz", "FREQ down to the first band");
    check_row(3, "160M", "band 160 m");
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_MHZ);
    check_row(3, "20M", "band of a typed frequency");
    PRESS(KEY_7, KEY_MHZ);
    check_row(3, "|           40M", "band of a one-digit frequency, where the entry cursor was");
    PRESS(KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_MHZ);
    PRESS(KEY_FREQ_DOWN);
    check_text(readings_get(READING_GEN_FREQ), "14.17500MHz", "FREQ down inside the band: to its middle");
    PRESS(KEY_1, KEY_4, KEY_POINT, KEY_5);
    check_value(row_has(3, "20M"), 0, "band hidden while a frequency is typed");
    PRESS(KEY_MHZ);
    check_value(row_has(3, "M"), 0, "no band outside the bands");

    /* S steps at 14.5 MHz: S9 is -73 dBm. From -100 dBm up to S5, S9, S9+10 dB. */
    check_value(row_has(5, "S"), 0, "no S units before an S step");
    PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-97.0dBm", "LEVEL up from -100 dBm");
    check_row(5, "|           S5", "S units below the level");
    PRESS(KEY_LEVEL_UP, KEY_LEVEL_UP, KEY_LEVEL_UP, KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-73.0dBm", "S9 below 30 MHz");
    check_row(5, "S9", "S9 shown");
    PRESS(KEY_LEVEL_UP);
    check_row(5, "S9+10dB", "S9+10 dB shown");
    for (int i = 0; i < 10; i++)
        PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-23.0dBm", "S9+50 dB: S9+60 dB is above the N socket's -20 dBm");
    PRESS(KEY_LEVEL);
    app_knob(-1);
    poll_all();
    check_row(5, "S9+49.9dB", "S units follow the knob");
    PRESS(KEY_SELECT, KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-23.0dBm", "LEVEL up from between two steps: the next step");
    PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-13.0dBm", "S9+60 dB at the BNC socket");
    PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-13.0dBm", "nothing above S9+60 dB");
    PRESS(KEY_SELECT);

    /* 30 dB external attenuator at the N socket: the level ends at -50 dBm, so at S9+20 dB. */
    level_store_external_attenuator(0, 300);
    PRESS(KEY_LEVEL, KEY_MINUS, KEY_6, KEY_0, KEY_DBM);
    for (int i = 0; i < 6; i++)
        PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-53.0dBm", "S steps end below the level limit with an external attenuator");
    level_store_external_attenuator(0, 0);

    /* A typed level ends the S units; above 30 MHz S9 is -93 dBm. */
    PRESS(KEY_LEVEL, KEY_MINUS, KEY_1, KEY_3, KEY_5, KEY_DBM);
    check_value(row_has(5, "S"), 0, "S units gone after a typed level");
    PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-127.0dBm", "S0 below 30 MHz");
    app_knob(-1);
    poll_all();
    check_row(5, "S0-0.1dB", "below S0");
    PRESS(KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_MHZ, KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-123.0dBm", "S4 above 30 MHz");
    for (int i = 0; i < 5; i++)
        PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-93.0dBm", "S9 above 30 MHz");
    PRESS(KEY_LEVEL_DOWN);
    check_row(5, "S8", "S8 above 30 MHz");

    /* An increment takes the keys back. */
    PRESS(KEY_LEVEL, KEY_DELTA_INCR, KEY_1, KEY_DB, KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-98.0dBm", "LEVEL up with a 1 dB increment");
    PRESS(KEY_FREQ, KEY_DELTA_INCR, KEY_1, KEY_KHZ, KEY_FREQ_UP);
    check_text(readings_get(READING_GEN_FREQ), "145.00100MHz", "FREQ up with a 1 kHz increment");

    /* Transmitter test: the receiver goes to the middle of the band, as a typed frequency. */
    app_init();
    PRESS(KEY_TX, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_MHZ);
    poll_all();
    PRESS(KEY_FREQ_UP);
    poll_all();
    check_row(2, "18.11800MHz", "TX FREQ up from 14.2 MHz");
    check_row(2, "18.11800MHz   17M", "band beside the TX frequency");
    check_row_has(3, "17M", 0, "no band below the TX frequency");
    PRESS(KEY_FREQ, KEY_7);
    poll_all();
    check_row_has(2, "17M", 0, "no band while a TX frequency is typed");
    PRESS(KEY_POINT, KEY_1, KEY_MHZ);
    poll_all();
    check_row(2, "40M", "band of the typed TX frequency");
    PRESS(KEY_FREQ, KEY_1, KEY_8, KEY_POINT, KEY_1, KEY_MHZ);
    poll_all();
    PRESS(KEY_FREQ_DOWN, KEY_FREQ_DOWN);
    poll_all();
    check_row(2, "10.12500MHz", "TX FREQ down twice");
    PRESS(KEY_RX);
    app_init();
    poll_all();
}

static void gpib_send_line(const char *text);
static void gpib_read_line(char *out, size_t size);

static bool screen_has(const char *text)
{
    for (int row = 0; row < SCREEN_ROWS; row++)
        if (row_has(row, text))
            return true;
    return false;
}

#define CAPTURE_SYNTH(...)                                                                         \
    do {                                                                                           \
        synth_writes_len = 0;                                                                      \
        synth_writes[0] = 0;                                                                       \
        capture_synth = 1;                                                                         \
        __VA_ARGS__;                                                                               \
        capture_synth = 0;                                                                         \
    } while (0)

/* Checks that the synthesizer was last loaded with freq (10 Hz units): the writes captured end
 * with what loading that frequency writes. Leaves the synthesizer at freq. */
static void check_generator(int32_t freq, const char *what)
{
    char got[sizeof synth_writes];

    snprintf(got, sizeof got, "%s", synth_writes);
    CAPTURE_SYNTH(synth_set_frequency(freq));
    size_t got_len = strlen(got);
    if (!synth_writes_len || got_len < synth_writes_len || strcmp(got + got_len - synth_writes_len, synth_writes)) {
        printf("FAIL: %s: the generator was not loaded with %ld0 Hz\n", what, (long)freq);
        failures++;
    }
}

static int worst_peak, level_moves;
static char worst_action[24];
static void press_watched(const char *action, uint8_t code, int8_t knob)
{
    int before[2];

    for (int bnc = 0; bnc < 2; bnc++)
        before[bnc] = socket_peak[bnc] = socket_level(bnc);
    watch_peaks = 1;
    if (knob)
        app_knob(knob);
    else if (code)
        app_key(code);
    else
        app_init(); /* a device clear */
    watch_peaks = 0;
    for (int bnc = 0; bnc < 2; bnc++) {
        int after = socket_level(bnc);
        int over = socket_peak[bnc] - (after > before[bnc] ? after : before[bnc]);

        level_moves += after != before[bnc];
        if (over > worst_peak) {
            worst_peak = over;
            snprintf(worst_action, sizeof worst_action, "%s", action);
        }
    }
}

/* Whatever changes the level, no socket may get more on the way than the higher of the levels
 * before and after, with the time the relays of the 10 dB pad and of the socket switch and the actuators of the other
 * pads take. */
static void test_no_level_peaks(void)
{
    static const uint8_t digits[] = {KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9};
    uint8_t calibration[0x17];
    uint32_t random = 2955;

    memcpy(calibration, &m.eeprom[0x700], sizeof calibration);
    memset(&m.eeprom[0x700], 0, sizeof calibration);
    app_init();
    worst_peak = level_moves = 0;
    for (int i = 0; i < 20000; i++) {
        random = random * 1103515245u + 12345u;
        int kind = (int)(random >> 16) % 14, level = (int)(random >> 8) % 1400;

        PRESS(KEY_RF_GEN, KEY_LEVEL);
        switch (kind) {
        case 0: case 1: case 2:
            PRESS(KEY_MINUS, digits[level / 1000], digits[level / 100 % 10], digits[level / 10 % 10],
                  KEY_POINT, digits[level % 10]);
            press_watched("typed level", KEY_DBM, 0);
            for (int n = 0; n < 8; n++)
                PRESS(KEY_DELETE); /* a level out of range stays on the screen */
            break;
        case 3: case 4: press_watched("knob up", 0, 1); break;
        case 5: case 6: press_watched("knob down", 0, -1); break;
        case 7: press_watched("S step up", KEY_LEVEL_UP, 0); break;
        case 8: press_watched("S step down", KEY_LEVEL_DOWN, 0); break;
        case 9: press_watched("SELECT", KEY_SELECT, 0); break;
        case 13: press_watched("device clear", 0, 0); break;
        default:
            press_watched("other mode", kind == 10 ? KEY_TX : (kind == 11 ? KEY_AF_GEN : KEY_DUPLEX), 0);
            if (level & 1)
                press_watched("SELECT in other mode", KEY_SELECT, 0);
            press_watched("back to RX", KEY_RX, 0);
            break;
        }
    }
    if (worst_peak || level_moves < 10000) {
        printf("FAIL: level peak of %d.%d dB, %s, %d level changes\n", worst_peak / 10, worst_peak % 10,
               worst_action, level_moves);
        failures++;
    }
    memcpy(&m.eeprom[0x700], calibration, sizeof calibration);
    app_init();
}

#define CAPTURE_LEVEL(...)                                                                         \
    do {                                                                                           \
        level_steps_len = 0;                                                                       \
        level_steps[0] = 0;                                                                        \
        captured_atten = m.io[REG_ATTEN - IO_BASE] & 0xF0u;                                        \
        captured_aux = m.io[REG_SYNTH_DATA - IO_BASE] >> 7;                                        \
        capture_level = 1;                                                                         \
        __VA_ARGS__;                                                                               \
        capture_level = 0;                                                                         \
    } while (0)

static void check_level_steps(const char *expected, const char *what)
{
    check_text(level_steps, expected, what);
}

/* The attenuator switches with the waits of the original, but for those before the level is raised, and always
 * lowers the level before it moves the socket switch and raises the level after that. The pads are 40, 40 and 20 dB in
 * REG_ATTEN bits 7-5 and 10 dB on the synthesizer register; bit 4 is the socket switch. */
static void test_attenuator_order(void)
{
    uint8_t calibration[0x17];

    memcpy(calibration, &m.eeprom[0x700], sizeof calibration);
    memset(&m.eeprom[0x700], 0, sizeof calibration); /* no offsets or trims: the table index is the position */
    m.key_row = m.key_col = -1;
    m.eeprom[PARAM_POWER_ON_RECALL & 0x7FFu] = 0;
    CAPTURE_LEVEL(app_power_on());
    check_level_steps("DAC 10dB-in 7000us E017=00 20ms E017=E0 35ms E017=C0 1400us 10dB-out 1400us DAC 35ms",
                      "power-on: DAC at zero, pads out, all in, then -100 dBm");

    /* A device clear goes straight there: the pads do not all go out. */
    PRESS(KEY_SELECT, KEY_RF_GEN, KEY_LEVEL, KEY_MINUS, KEY_3, KEY_0, KEY_DBM);
    CAPTURE_LEVEL(app_init());
    check_level_steps("E017=B0 1400us E017=F0 1400us 35ms DAC E017=E0 7000us E017=C0 1400us 10dB-out 1400us 35ms",
                      "device clear from -30 dBm on the BNC socket");
    PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_MINUS, KEY_9, KEY_9, KEY_DBM);
    app_init();
    check_value(m.io[REG_ATTEN - IO_BASE] & 0xF0u, 0xC0, "device clear from -99 dBm: no hysteresis");

    /* A typed value lowers the level first: pads in and the DAC down, then pads out. */
    PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_MINUS, KEY_5, KEY_9);
    CAPTURE_LEVEL(PRESS(KEY_DBM));
    check_level_steps("E017=E0 1400us 10dB-in 7000us 35ms DAC E017=60 1400us E017=20 1400us 35ms",
                      "typed -59 dBm: lower first");

    /* Hysteresis: from 30 dB, the knob keeps the step up to 40.9 dB. */
    for (int i = 0; i < 10; i++)
        app_knob(-1);
    CAPTURE_LEVEL(app_knob(-1));
    check_level_steps("DAC", "knob to -60.1 dBm: same step, only the DAC");
    for (int i = 0; i < 8; i++)
        app_knob(-1);
    /* Stepped down: lower first too, where the original raises first. */
    CAPTURE_LEVEL(app_knob(-1));
    check_level_steps("E017=60 1400us 35ms E017=40 1400us 10dB-out 1400us DAC 35ms",
                      "knob down to -61 dBm: lower first");
    CAPTURE_LEVEL(app_knob(1));
    check_level_steps("DAC", "knob up to -60.9 dBm: the new step stays");

    /* A typed value has no hysteresis. */
    PRESS(KEY_MINUS, KEY_5, KEY_9, KEY_POINT, KEY_5, KEY_DBM, KEY_MINUS, KEY_6, KEY_0, KEY_POINT, KEY_5);
    CAPTURE_LEVEL(PRESS(KEY_DBM));
    check_level_steps("E017=60 1400us 35ms E017=40 1400us 10dB-out 1400us DAC 35ms", "typed -60.5 dBm: the next step");

    /* Lower, then the socket, then raise: never above -45.5 dBm on either socket. */
    PRESS(KEY_MINUS, KEY_4, KEY_5, KEY_POINT, KEY_5, KEY_DBM);
    CAPTURE_LEVEL(PRESS(KEY_SELECT));
    check_level_steps("E017=60 1400us 35ms DAC E017=70 7000us E017=50 1400us 35ms", "BNC socket: lower first");

    /* The transmitter test parks the generator at 100 dB whatever the receiver test had; the
     * socket switch alone changes with SELECT. */
    CAPTURE_LEVEL(PRESS(KEY_TX));
    check_level_steps("E017=D0 1400us E017=F0 1400us 35ms E017=E0 7000us DAC 35ms", "TX: 100 dB, lower first");
    CAPTURE_LEVEL(PRESS(KEY_SELECT));
    check_level_steps("DAC E017=F0 7000us", "TX SELECT: only the socket, and the DAC as before");
    PRESS(KEY_SELECT);
    CAPTURE_LEVEL(PRESS(KEY_RX));
    check_level_steps("DAC E017=F0 7000us E017=70 1400us E017=50 1400us 35ms", "back to RX: lower first");
    memcpy(&m.eeprom[0x700], calibration, sizeof calibration);
    app_init();
}

static uint16_t level_dac(void)
{
    return (uint16_t)((m.io[REG_LEVEL_DAC_HIGH - IO_BASE] << 8) | (m.io[REG_LEVEL_DAC_LOW - IO_BASE] & 0xC0u));
}

static void check_level_registers(uint8_t atten, uint8_t pad_10db_out, uint16_t dac, const char *what)
{
    char name[96];

    snprintf(name, sizeof name, "%s: E017", what);
    check_value(m.io[REG_ATTEN - IO_BASE], atten, name);
    snprintf(name, sizeof name, "%s: 10 dB pad", what);
    check_value(m.io[REG_SYNTH_DATA - IO_BASE] >> 7, pad_10db_out, name);
    snprintf(name, sizeof name, "%s: DAC", what);
    check_value(level_dac(), dac, name);
}

/* The register menu, the calibration data menu and PO write the level registers past level.c.
 * The next level set must still be the one shown. */
static void test_level_after_direct_writes(void)
{
    uint8_t atten, pad_10db_out;
    uint16_t dac;

    app_init();
    poll_all();
    m.eeprom[0x6BB] = 0; /* PO allowed */
    PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_MINUS, KEY_1, KEY_0, KEY_0, KEY_DBM);
    atten = m.io[REG_ATTEN - IO_BASE];
    pad_10db_out = m.io[REG_SYNTH_DATA - IO_BASE] >> 7;
    dac = level_dac();

    machine_gpib_set_remote(&m, true);
    gpib_send_line("PO57367,11"); /* E017: all three pads out */
    gpib_send_line("PO57371,238"); /* E01B */
    machine_gpib_set_remote(&m, false);
    poll_all();
    check_level_registers(0x0B, pad_10db_out, (uint16_t)(0xEE00u | (dac & 0xC0u)), "PO reaches the registers");
    PRESS(KEY_MINUS, KEY_1, KEY_0, KEY_0, KEY_DBM);
    check_level_registers(atten, pad_10db_out, dac, "-100 dBm typed again after PO");

    hal_write(REG_ATTEN, 0x1B);
    hal_write(REG_SYNTH_DATA, 0xF0);
    hal_write(REG_LEVEL_DAC_HIGH, 0xFF);
    app_restore_screen();
    check_level_registers(atten, pad_10db_out, dac, "receiver test after the register menu");

    PRESS(KEY_AF_GEN);
    atten = m.io[REG_ATTEN - IO_BASE];
    pad_10db_out = m.io[REG_SYNTH_DATA - IO_BASE] >> 7;
    dac = level_dac();
    hal_write(REG_ATTEN, 0x0B);
    hal_write(REG_LEVEL_DAC_HIGH, 0xFF);
    app_restore_screen();
    check_level_registers(atten, pad_10db_out, dac, "audio test after the register menu");

    hal_write(REG_ATTEN, 0x0B);
    hal_write(REG_SYNTH_DATA, 0xF0);
    hal_write(REG_LEVEL_DAC_HIGH, 0xFF);
    level_set_lowest();
    check_value(m.io[REG_ATTEN - IO_BASE] & 0xE0, 0xE0, "lowest level after the register menu: pads");
    check_value(m.io[REG_SYNTH_DATA - IO_BASE] & 0x80, 0, "lowest level after the register menu: 10 dB pad");

    /* PO puts the 10 dB pad in where the next level wants it too: nothing to switch, and a
     * synthesizer load afterwards must keep it in. */
    PRESS(KEY_RX);
    machine_gpib_set_remote(&m, true);
    gpib_send_line("RGLV-60DM");
    check_value(m.io[REG_SYNTH_DATA - IO_BASE] >> 7, 1, "-60 dBm: 10 dB pad out");
    gpib_send_line("PO57345,112"); /* E001: the pad in */
    gpib_send_line("RGLV-70DM");
    gpib_send_line("RGFR145MZ");
    check_value(m.io[REG_SYNTH_DATA - IO_BASE] >> 7, 0, "-70 dBm after PO and a new frequency: 10 dB pad in");
    machine_gpib_set_remote(&m, false);
    app_init();
    poll_all();
}

/* Not in the original: AM pressed again from the front panel gives USB, then LSB, then AM. In the
 * receiver test the generator sits 1 kHz off the frequency shown, in the transmitter test the
 * carrier is shown. */
static void test_ssb(void)
{
    instrument_settings settings, back;
    uint8_t image[SETTINGS_IMAGE_SIZE];
    const uint16_t slot5 = 4u * 45u; /* EEPROM offset of slot 5 */

    app_init();
    poll_all();
    m.eeprom[0x6BB] = 0; /* storing allowed */
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_1, KEY_8, KEY_MHZ);
    check_modulation_after(7, 5, 0x80, 0xB, 3, "AM key: 1 kHz, 50 %");
    check_value(screen_has("USB"), 0, "no sideband with AM");

    CAPTURE_SYNTH(check_modulation_after(7, 5, 0x00, 0xB, 3, "AM again: USB, AM at 0 % and on"));
    check_generator(1418100, "USB: generator 1 kHz above");
    check_text(readings_get(READING_GEN_FREQ), "14.18000MHz", "USB: the receiver's frequency shown");
    check_text(readings_get(READING_MOD_SET_LEVEL), "0%", "USB: AM at 0 % over GPIB");
    check_row(8, "|    LEVEL: USB ", "USB in place of the AM depth");

    CAPTURE_SYNTH(PRESS(KEY_AM_PERCENT));
    check_generator(1417900, "LSB: generator 1 kHz below");
    check_value(row_has(3, "LSB"), 0, "nothing below the frequency");
    check_row(8, "LEVEL: LSB ", "LSB in place of the AM depth");
    CAPTURE_SYNTH(app_knob(1));
    check_generator(1417905, "LSB: the knob moves the frequency shown");
    check_text(readings_get(READING_GEN_FREQ), "14.18005MHz", "LSB: knob step");
    CAPTURE_SYNTH(PRESS(KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_MHZ));
    check_generator(1419900, "LSB: a typed frequency is the receiver's");
    PRESS(KEY_1, KEY_4);
    PRESS(KEY_DELETE, KEY_DELETE);

    /* Stored in bit 7 of slot bytes 39 and 35, which the original never reads. */
    PRESS(KEY_STORE, KEY_0, KEY_5);
    check_value(m.eeprom[slot5 + 39u] & 0x80u, 0x80, "slot: SSB bit");
    check_value(m.eeprom[slot5 + 35u] & 0x80u, 0x80, "slot: LSB bit");
    check_value((m.eeprom[slot5 + 39u] >> 5) & 3u, 1, "slot: still RX for the original");
    CAPTURE_SYNTH(PRESS(KEY_FM));
    check_generator(1420000, "FM ends the SSB test");
    check_value(screen_has("LSB"), 0, "no sideband with FM");
    CAPTURE_SYNTH(PRESS(KEY_RECALL, KEY_0, KEY_5));
    check_generator(1419900, "RECALL of an LSB slot");
    check_row(8, "LEVEL: LSB ", "LSB after RECALL");
    check_text(readings_get(READING_MOD_SET_LEVEL), "0%", "AM at 0 % after RECALL");

    /* The settings image keeps it in EC34, a byte the original never reads. */
    app_get_settings(&settings);
    settings_to_image(&settings, image);
    check_value(image[0x34], SIDEBAND_LSB, "image: sideband in EC34");
    check_value(image[0x31], 1, "image: mode");
    check_value(settings_image_plausible(image), 1, "image with a sideband is plausible");
    settings_from_image(image, &back);
    check_value(back.sideband, SIDEBAND_LSB, "image: sideband back");
    image[0x34] = 3;
    check_value(settings_image_plausible(image), 0, "image: sideband 3 is not plausible");

    /* The receiver test finds it again after the audio test, DUPLEX and the transmitter test. */
    static const uint8_t elsewhere[] = {KEY_AF_GEN, KEY_DUPLEX, KEY_TX};
    for (size_t i = 0; i < sizeof elsewhere; i++) {
        PRESS(elsewhere[i]);
        poll_all();
        if (elsewhere[i] == KEY_DUPLEX)
            check_value(screen_has("LSB"), 0, "no sideband in DUPLEX");
        CAPTURE_SYNTH(PRESS(KEY_RX));
        check_generator(1419900, "LSB again after another mode");
        check_row(8, "LSB", "LSB shown again after another mode");
    }

    /* Any other modulation ends it: here the knob on the AM depth. */
    PRESS(KEY_SET_MOD, KEY_LEVEL);
    CAPTURE_SYNTH(app_knob(1));
    check_generator(1420000, "AM depth changed: generator back on the frequency shown");
    check_value(screen_has("LSB"), 0, "no sideband at 1 % AM");
    check_row(8, ": 1%", "AM depth shown again");

    /* The first press always sets the standard AM, whatever AM there was. */
    PRESS(KEY_SET_MOD, KEY_LEVEL, KEY_8, KEY_0, KEY_AM_PERCENT, KEY_RF_GEN);
    check_text(readings_get(READING_MOD_SET_LEVEL), "80%", "80 % AM typed");
    PRESS(KEY_AM_PERCENT);
    check_text(readings_get(READING_MOD_SET_LEVEL), "50%", "AM after 80 % AM: 50 %");
    check_value(screen_has("USB"), 0, "AM after 80 % AM: no sideband");
    PRESS(KEY_MOD_ON_OFF, KEY_AM_PERCENT);
    check_value(app_mod_off(), 0, "AM after MOD OFF: modulation on");
    check_value(screen_has("USB"), 0, "AM after MOD OFF: no sideband");
    PRESS(KEY_SET_MOD, KEY_FREQ, KEY_2, KEY_KHZ, KEY_RF_GEN, KEY_AM_PERCENT);
    check_value(screen_has("USB"), 0, "AM after AM with 2 kHz: no sideband");
    PRESS(KEY_AM_PERCENT);
    check_row(8, "LEVEL: USB ", "AM after the standard AM: USB");
    PRESS(KEY_AM_PERCENT, KEY_AM_PERCENT);
    check_value(screen_has("SB"), 0, "AM again after LSB");

    /* At the ends of the range only the sideband with the generator inside it is there. */
    PRESS(KEY_FREQ, KEY_1, KEY_0, KEY_0, KEY_0, KEY_MHZ);
    check_text(readings_get(READING_GEN_FREQ), "1000.0000MHz", "1000 MHz");
    CAPTURE_SYNTH(PRESS(KEY_AM_PERCENT));
    check_row(8, "LEVEL: LSB ", "1000 MHz: AM again goes to LSB");
    check_generator(99999900, "1000 MHz LSB");
    PRESS(KEY_AM_PERCENT);
    check_value(screen_has("SB"), 0, "1000 MHz: AM after LSB");
    PRESS(KEY_POINT, KEY_4, KEY_MHZ, KEY_AM_PERCENT);
    check_row(8, "LEVEL: USB ", "0.4 MHz: USB");
    PRESS(KEY_AM_PERCENT);
    check_value(screen_has("SB"), 0, "0.4 MHz: AM after USB");
    PRESS(KEY_9, KEY_9, KEY_9, KEY_POINT, KEY_9, KEY_9, KEY_8, KEY_MHZ, KEY_AM_PERCENT);
    for (int i = 0; i < 100; i++)
        app_knob(1);
    CAPTURE_SYNTH(app_knob(1));
    check_text(readings_get(READING_GEN_FREQ), "999.99900MHz", "USB: the knob stops 1 kHz below the end");
    check_generator(100000000, "USB: the generator at the end of its range");
    PRESS(KEY_1, KEY_0, KEY_0, KEY_0, KEY_MHZ);
    check_text(readings_get(READING_GEN_FREQ), "999.99900MHz", "USB: 1000 MHz is out of range");
    PRESS(KEY_DELETE, KEY_DELETE, KEY_DELETE, KEY_DELETE);
    app_get_settings(&settings);
    settings.rf_hz = 1000000000u;
    app_set_settings(&settings);
    check_value(screen_has("USB"), 0, "RECALL of a sideband that does not fit: AM at 0 %");
    PRESS(KEY_AM_PERCENT, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_MHZ);

    /* Over GPIB the key always sets AM. */
    PRESS(KEY_RF_GEN, KEY_AM_PERCENT);
    machine_gpib_set_remote(&m, true);
    gpib_send_line("AM");
    check_text(readings_get(READING_MOD_SET_LEVEL), "50%", "GPIB AM after AM: still AM");
    check_value(screen_has("USB"), 0, "GPIB AM: no sideband");
    machine_gpib_set_remote(&m, false);

    /* Transmitter test: a carrier at 145.500 MHz with a 1 kHz tone counts 145.501 MHz in USB. */
    app_init();
    poll_all();
    machine_set_rf_input(&m, 145501000u, 1000.0, false);
    PRESS(KEY_TX);
    for (int i = 0; i < 3000; i++)
        poll_all();
    check_row(2, "145.501000MHz", "TX: frequency counted");
    PRESS(KEY_AM_PERCENT);
    check_value(tx_mod_kind(), 1, "TX: AM key selects AM");
    check_value(screen_has("USB"), 0, "TX: AM, no sideband yet");
    PRESS(KEY_AM_PERCENT);
    for (int i = 0; i < 300; i++)
        poll_all();
    check_row(2, "145.500000MHz", "TX USB: the carrier");
    check_row(8, "|    LEVEL: 0%   USB", "TX USB three spaces after the AM reading");
    check_value(row_has(3, "USB"), 0, "TX: nothing below the frequency");
    static const struct {
        uint8_t adc;
        const char *row;
    } depths[] = {{20, "|    LEVEL: 10%  USB"}, {250, "|    LEVEL: 125% USB"}, {0, "|    LEVEL: 0%   USB"}};
    for (size_t i = 0; i < sizeof depths / sizeof depths[0]; i++) {
        m.adc[0] = m.adc[1] = depths[i].adc;
        for (int j = 0; j < 3000; j++)
            poll_all();
        check_row(8, depths[i].row, "TX USB in the same column for any AM reading");
    }
    PRESS(KEY_AM_PERCENT);
    for (int i = 0; i < 300; i++)
        poll_all();
    check_row(2, "145.502000MHz", "TX LSB: the carrier");
    check_row(8, "LEVEL: 0%   LSB", "TX LSB after the AM reading");
    PRESS(KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_POINT, KEY_5, KEY_MHZ);
    for (int i = 0; i < 3000; i++)
        poll_all();
    check_row(3, "+2.00kHz", "TX LSB: offset of the carrier from the typed frequency");
    app_get_settings(&settings);
    check_value(settings.sideband, SIDEBAND_LSB, "TX: sideband in the settings");

    /* Without a transmitter the counter reads next to nothing: shown as it is. */
    PRESS(KEY_TX);
    for (uint8_t i = 0; i < 2; i++) { /* LSB, then USB */
        static const uint32_t no_transmitter[] = {0u, 300u};

        for (size_t j = 0; j < 2; j++) {
            char expected[24];

            m.rf_model = false;
            machine_set_rf(&m, no_transmitter[j], true);
            for (int k = 0; k < 3000; k++)
                poll_all();
            snprintf(expected, sizeof expected, "TX FREQ : %luHz", (unsigned long)no_transmitter[j]);
            check_row(2, expected, i ? "TX USB without a transmitter" : "TX LSB without a transmitter");
        }
        if (!i)
            PRESS(KEY_AM_PERCENT, KEY_AM_PERCENT);
    }
    PRESS(KEY_AM_PERCENT); /* LSB again */
    machine_set_rf_input(&m, 145501000u, 1000.0, false);
    for (int i = 0; i < 3000; i++)
        poll_all();
    check_row(2, "145.502000MHz", "TX LSB: the carrier again");

    /* The audio test has no sideband to store. */
    PRESS(KEY_RX, KEY_AF_GEN);
    app_get_settings(&settings);
    check_value(settings.audio, 1, "audio test");
    check_value(settings.sideband, SIDEBAND_NONE, "audio test: no sideband in the settings");
    PRESS(KEY_RX, KEY_TX);

    PRESS(KEY_AM_PERCENT);
    for (int i = 0; i < 3000; i++)
        poll_all();
    check_row(2, "145.501000MHz", "TX: AM again, the frequency counted");
    check_value(screen_has("SB"), 0, "TX: no sideband after LSB");
    PRESS(KEY_AM_PERCENT, KEY_FM);
    for (int i = 0; i < 300; i++)
        poll_all();
    check_value(screen_has("USB"), 0, "TX: FM ends USB with the next reading");

    /* AM twice before the first AM reading: the FM reading is not shown as an AM depth. */
    m.adc[0] = m.adc[1] = 100;
    for (int i = 0; i < 3000; i++)
        poll_all();
    check_row(8, "kHz", "TX FM reading");
    PRESS(KEY_AM_PERCENT, KEY_AM_PERCENT);
    check_row(8, "|    LEVEL:      USB", "TX USB before the first AM reading");
    for (int i = 0; i < 3000; i++)
        poll_all();
    check_row(8, "%  USB", "TX USB with an AM reading");
    m.adc[0] = m.adc[1] = 0;
    PRESS(KEY_RX);
    machine_set_rf_input(&m, 0u, 0.0, false);
    app_init();
    poll_all();
}

/* A receiver under test at AF INPUT, tuned to the generator: polls until the search ends or the
 * time runs out (one poll is 0.4 ms of emulated time). */
static receiver_model receiver = {-118.0, 1.0, 1.0};

static void poll_receiver(int polls)
{
    for (int i = 0; i < polls; i++) {
        instrument_settings now;
        bool modulated = (m.io[REG_LEVEL_DAC_LOW - IO_BASE] & 0x0Fu) != 7u;

        app_get_settings(&now);
        machine_set_receiver(&m, &receiver, now.level_tenths / 10.0, now.af_freq / 10.0, modulated);
        poll_all();
    }
}

static int search_until_done(void)
{
    int polls = 0;

    while (polls < 250000 && (sens_phase_now() == SENS_CHECKING || sens_phase_now() == SENS_SEARCHING)) {
        poll_receiver(100);
        polls += 100;
    }
    return polls;
}

static int gen_level_tenths(void)
{
    instrument_settings now;

    app_get_settings(&now);
    return now.level_tenths;
}

static void check_found_near(double expected_dbm, double tolerance, const char *what)
{
    double found = gen_level_tenths() / 10.0;

    if (sens_phase_now() != SENS_FOUND || found < expected_dbm - tolerance || found > expected_dbm + tolerance) {
        printf("FAIL: %s: phase %d at %.1f dBm, expected about %.1f dBm\n", what, sens_phase_now(), found,
               expected_dbm);
        failures++;
    }
}

/* Whether the box of the sensitivity search shows the text in one of its rows. */
static bool box_has(const char *text)
{
    for (int row = 18; row <= 30; row++)
        if (row_has(row, text))
            return true;
    return false;
}

/* RF GEN first, so that SINAD S/N marks the reading the meter shows. */
#define SEARCH(...) PRESS(KEY_RF_GEN, KEY_SINAD_SN, __VA_ARGS__, KEY_DB)

/* SINAD S/N marks the reading; a target ended with dB searches for the generator level. */
static void test_sensitivity_search(void)
{
    app_init();
    poll_all();
    if (meter_mode() != MEASURE_SINAD)
        app_command_key(KEY_SINAD_SN); /* this EEPROM's default is S/N */
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_MHZ);

    /* Marking from the front panel; GPIB switches as the original does. */
    PRESS(KEY_SINAD_SN);
    check_row(13, "sinad:", "first press marks SINAD");
    PRESS(KEY_SINAD_SN);
    check_row(13, "s/n:", "second press switches to S/N, still marked");
    PRESS(KEY_SINAD_SN, KEY_RF_GEN);
    check_row(13, "SINAD:", "RF GEN takes the mark away");
    app_command_key(KEY_SINAD_SN);
    check_row(13, "S/N:", "the key by GPIB switches at once");
    app_command_key(KEY_SINAD_SN);

    /* The target is typed over the reading; above 40 dB it stays there. */
    PRESS(KEY_SINAD_SN, KEY_4, KEY_5, KEY_DB);
    check_row(13, "45", "a target above 40 dB stays typed");
    check_value(sens_phase_now(), SENS_OFF, "no search for 45 dB");
    PRESS(KEY_DELETE, KEY_DELETE, KEY_1, KEY_2);
    check_row(13, "sinad: 12", "target typed over the reading");
    PRESS(KEY_DB);
    check_text(readings_get(READING_GEN_LEVEL), "-73.0dBm", "the search starts at S9 below 30 MHz");
    check_row(20, "12.0dB SINAD", "title of the box");
    check_row(22, "CHECKING S9", "checking at S9");

    /* The receiver's volume too low, then right: the search starts by itself. */
    receiver.af_volts = 0.08;
    poll_receiver(3000);
    check_row(22, "INCR AF LEVEL", "volume too low");
    receiver.af_volts = 0.4; /* a small receiver at full volume */
    poll_receiver(3000);
    check_row(22, "SEARCHING", "searching once the audio is right");
    search_until_done();
    check_found_near(-118.0, 1.0, "12 dB SINAD of a receiver with 1 dB per dB");
    check_row(22, "FOUND AT", "result in the box");
    {
        char dbm[16];

        snprintf(dbm, sizeof dbm, "%s", readings_get(READING_GEN_LEVEL));
        check_row(24, dbm, "result in dBm first, as GEN LEVEL was typed");
    }
    check_row(26, "uV ", "result also as a voltage");

    /* Any key closes the box. */
    PRESS(KEY_RF_GEN);
    check_value(sens_phase_now(), SENS_OFF, "a key ends the search");
    check_value(box_has("FOUND"), 0, "a key closes the box");

    /* FM just above its threshold: 3 dB of SINAD per dB. */
    receiver.sens_dbm = -121.0;
    receiver.slope = 3.0;
    SEARCH(KEY_1, KEY_2);
    search_until_done();
    check_found_near(-121.0, 0.7, "12 dB SINAD of a steep receiver");

    /* S/N: the modulation goes off for the noise. 20 dB S/N is 8.3 dB above 12 dB SINAD here. */
    receiver.sens_dbm = -118.0;
    receiver.slope = 1.0;
    SEARCH(KEY_SINAD_SN, KEY_2, KEY_0);
    check_row(20, "20.0dB S/N", "title of an S/N search");
    search_until_done();
    check_found_near(-109.7, 1.0, "20 dB S/N");
    app_command_key(KEY_SINAD_SN); /* back to SINAD */

    /* A level typed as a voltage: the result first as a voltage. */
    PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_1, KEY_HZ);
    SEARCH(KEY_1, KEY_2);
    search_until_done();
    check_found_near(-118.0, 1.0, "12 dB SINAD with the level in uV");
    check_row(24, "uV ", "result as a voltage first, as GEN LEVEL was typed");
    check_row(26, "dBm", "result also in dBm");
    PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_MINUS, KEY_1, KEY_0, KEY_0, KEY_DBM);

    /* Stopped partway: the level stays where the search left it. */
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    int partway = gen_level_tenths();
    app_knob(1);
    check_value(sens_phase_now(), SENS_OFF, "the knob ends the search");
    check_value(gen_level_tenths(), partway, "the level stays where the search stopped");

    /* A receiver more sensitive than the generator goes: the level limit. */
    receiver.sens_dbm = -150.0;
    SEARCH(KEY_1, KEY_2);
    search_until_done();
    check_value(sens_phase_now(), SENS_LIMIT, "target below the lowest level");
    check_row(24, "LEVEL LIMIT", "level limit in the box");
    check_value(gen_level_tenths(), -1400, "at the lowest level of the N socket");

    /* A deaf receiver, a wrong tone, the modulation off. */
    receiver.sens_dbm = -60.0;
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    check_row(22, "S9 SINAD LOW", "SINAD at S9 too low");
    receiver.sens_dbm = -118.0;
    PRESS(KEY_SET_MOD, KEY_FREQ, KEY_1, KEY_POINT, KEY_3, KEY_KHZ);
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    check_row(22, "FREQ NOT 1kHz", "tone not at 1 kHz");
    receiver.sens_dbm = -60.0;
    receiver.af_volts = 0.08;
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    check_row(22, "INCR AF LEVEL", "three problems: the volume");
    check_row(24, "FREQ NOT 1kHz", "three problems: the tone");
    check_row(26, "S9 SINAD LOW", "three problems: the SINAD");
    receiver.sens_dbm = -118.0;
    receiver.af_volts = 4.0;
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    check_row(22, "DECR AF LEVEL", "volume too high");
    receiver.sens_dbm = -118.0;
    receiver.af_volts = 1.0;
    PRESS(KEY_SET_MOD, KEY_FREQ, KEY_1, KEY_KHZ);
    PRESS(KEY_MOD_ON_OFF);
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    check_value(box_has("MOD IS OFF"), 1, "modulation off");
    PRESS(KEY_MOD_ON_OFF);

    /* Above 30 MHz S9 is -93 dBm; in the scope view the search shows the bar charts. */
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_MHZ, KEY_SCOPE);
    SEARCH(KEY_1, KEY_2);
    check_text(readings_get(READING_GEN_LEVEL), "-93.0dBm", "S9 above 30 MHz");
    check_row(17, "AF VOLTS", "bar charts back for the search");
    PRESS(KEY_RF_GEN);
    app_init();
    poll_all();
}

static void check_gpib_answer(const char *command, const char *expected)
{
    char answer[32];

    gpib_send_line(command);
    gpib_read_line(answer, sizeof answer);
    check_text(answer, expected, command);
}

/* Whether the command leaves the data error, or an entry error with this number (0: none). */
static void check_search_refused(const char *command, uint8_t entry_error, const char *what)
{
    char number[8];

    machine_gpib_serial_poll(&m);
    gpib_send_line(command);
    check_value(sens_phase_now(), SENS_OFF, what);
    snprintf(number, sizeof number, "%u", entry_error);
    check_value(machine_gpib_serial_poll(&m) & 0x3F, entry_error ? 0x30 : 0x28, what);
    if (entry_error)
        check_gpib_answer("ER\n", number);
}

/* SN with a target over GPIB starts the same search, and RD41 tells how far it is. */
static void test_sensitivity_search_gpib(void)
{
    app_init();
    poll_all();
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_MHZ);
    receiver = (receiver_model){-118.0, 1.0, 1.0};
    gpib_send_line("PG\n");
    check_gpib_answer("RD41\n", "OFF");

    /* One digit up to 3 stays the original's choice of the reading. */
    for (int n = 0; n <= 3; n++) {
        char command[8];

        snprintf(command, sizeof command, "SN%d\n", n);
        gpib_send_line(command);
        check_value(meter_mode(), n == 0 ? MEASURE_DBV : n == 1 ? MEASURE_SINAD : n == 2 ? MEASURE_SN : MEASURE_DISTORTION,
                    command);
        check_value(sens_phase_now(), SENS_OFF, command);
    }

    /* From the distortion: a search for a SINAD. Reading does not disturb it, and the next command in the
     * line is still carried out. */
    gpib_send_line("SN12BP\n");
    check_value(meter_mode(), MEASURE_SINAD, "SN12 measures the SINAD");
    check_value(sens_target(), 120, "SN12");
    check_text(readings_get(READING_GEN_LEVEL), "-93.0dBm", "SN12 starts at S9");
    check_gpib_answer("RD41\n", "CHECKING");
    receiver.af_volts = 0.08;
    poll_receiver(3000);
    check_gpib_answer("RD41\n", "CHECKING,AF LOW");
    receiver.af_volts = 1.0;
    poll_receiver(3000);
    check_gpib_answer("RD41\n", "SEARCHING");
    search_until_done();
    check_found_near(-118.0, 1.0, "SN12");
    check_gpib_answer("RD41\n", "FOUND");
    check_gpib_answer("RD28\n", readings_get(READING_GEN_LEVEL));

    /* S/N chosen before; tenths; 3 dB. */
    gpib_send_line("SN2 SN20.5\n");
    check_value(meter_mode(), MEASURE_SN, "SN2 before the target");
    check_value(sens_target(), 205, "SN20.5");
    gpib_send_line("SN1 SN3.0\n");
    check_value(meter_mode(), MEASURE_SINAD, "SN1 before the target");
    check_value(sens_target(), 30, "SN3.0");
    gpib_send_line("SN4\n");
    check_value(sens_target(), 40, "SN4");
    gpib_send_line("LV\n");
    check_gpib_answer("RD41\n", "OFF");

    /* No search: target out of range, HOLD, HELP, and outside the receiver test. */
    machine_gpib_set_remote(&m, true);
    check_search_refused("SN40.1\n", 4, "no search for 40.1 dB");
    check_search_refused("SN99999999999\n", 4, "no search for a huge target");
    check_search_refused("SN0.9\n", 5, "no search for 0.9 dB");
    machine_gpib_set_remote(&m, false);
    poll_all();
    PRESS(KEY_HOLD_DISPLAY);
    check_search_refused("SN12\n", 0, "no search during HOLD");
    PRESS(KEY_HOLD_DISPLAY, KEY_HELP);
    check_search_refused("SN12\n", 0, "no search in HELP");
    PRESS(KEY_HELP, KEY_TX);
    check_search_refused("SN12\n", 0, "no search in the transmitter test");
    PRESS(KEY_RX, KEY_DUPLEX);
    check_search_refused("SN12\n", 0, "no search in DUPLEX");
    PRESS(KEY_RX);
    machine_set_af_input(&m, 0.0, 0.0, 0.0);
    app_init();
    poll_all();
}

/* HELP held while switching on skips RECALL 00; another key does not. */
static void test_power_on_help(void)
{
    char defaults[24], entered[24];

    m.eeprom[0x6BB] = 0;
    m.eeprom[0x693] = 0;
    app_power_on();
    poll_all();
    snprintf(defaults, sizeof defaults, "%s", readings_get(READING_GEN_FREQ));
    m.eeprom[0x693] = 1;
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_5, KEY_MHZ);
    poll_all();
    snprintf(entered, sizeof entered, "%s", readings_get(READING_GEN_FREQ));

    m.key_row = 0; /* TX held */
    m.key_col = 0;
    m.key_irq = true;
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_FREQ), entered, "RF frequency with TX held at power-on");
    check_value(m.key_irq, 0, "key latch after power-on with TX held");

    m.key_row = 2; /* HELP held */
    m.key_col = 0;
    m.key_irq = true;
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_FREQ), defaults, "RF frequency with HELP held at power-on");
    check_value(m.key_irq, 0, "key latch after power-on with HELP held");
    m.key_row = m.key_col = -1;

    m.eeprom[0x693] = 0;
    app_init();
    poll_all();
}

/* The first HELP page shows the name of the firmware and the version of the build. */
static void test_help_version(void)
{
    PRESS(KEY_HELP);
    poll_all();
    check_row(29, "2955 OPEN FIRMWARE DK3JF", "HELP: name");
    check_row(30, "VERSION 1.1", "HELP: version");
    PRESS(KEY_HOLD_DISPLAY); /* RETURN */
    poll_all();
    check_value(help_active(), 0, "HELP closed after the version");
}

/* RECALL at power-on from a damaged NOVRAM: the instrument still starts, and whatever is damaged
 * keeps its start value. */
static void test_damaged_last_session(void)
{
    uint8_t *novram = &m.io[0xEC00 - IO_BASE];
    char freq[24], deviation[24], increment[24] = "";
    instrument_settings s = {0};

    m.eeprom[0x6BB] = 0;
    m.eeprom[0x693] = 0;
    app_power_on();
    poll_all();
    snprintf(freq, sizeof freq, "%s", readings_get(READING_GEN_FREQ));
    snprintf(deviation, sizeof deviation, "%s", readings_get(READING_MOD_SET_LEVEL));

    m.eeprom[0x693] = 1;
    memset(novram, 0xFF, SETTINGS_IMAGE_SIZE);
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_FREQ), freq, "RF frequency after power-on from an erased NOVRAM");
    memset(novram, 0x00, SETTINGS_IMAGE_SIZE);
    app_power_on();
    poll_all();
    check_value(app_is_transmit(), 0, "transmit mode after power-on from an empty NOVRAM");
    check_text(readings_get(READING_GEN_FREQ), freq, "RF frequency after power-on from an empty NOVRAM");

    /* A good image with damaged values in it. */
    s.rf_hz = 145500000u;
    s.level_unit = LEVEL_UNIT_DBM;
    s.level_tenths = -730;
    s.mod_kind = 2u;
    s.af_level = 1000;
    s.deviation = 3000000u; /* 300 kHz */
    s.rf_level_inc = -5;
    s.sat_on = 1u;
    s.af_freq = 0; /* the frequency of the sub-audible tone */
    s.sat_level = 2000;
    settings_to_image(&s, novram);
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_FREQ), "145.50000MHz", "RF frequency recalled next to damaged values");
    check_text(readings_get(READING_GEN_LEVEL), "-73.0dBm", "RF level recalled next to damaged values");
    check_text(readings_get(READING_MOD_SET_LEVEL), deviation, "damaged deviation not recalled");
    app_format_increment(READING_RF_LEVEL_INC, increment);
    check_text(increment, "", "damaged level increment not recalled");
    check_value(app_sat_on(), 0, "sub-audible tone with a damaged frequency");

    m.eeprom[0x693] = 0;
    app_init();
    poll_all();
}

/* The AF generator starts at 10 mV as it leaves the attenuator accessory. */
static void test_af_default(void)
{
    tx_store_af_attenuator(0);
    app_init();
    check_value(tx_duplex_af_level(), 100, "default AF level without attenuator");

    tx_store_af_attenuator(300);
    app_init();
    check_value(tx_duplex_af_level(), 3162, "default generator level behind 30 dB");
    PRESS(KEY_TX);
    poll_all();
    check_text(readings_get(READING_AF_GEN_LEVEL), "10.0mV", "default AF level shown behind 30 dB");

    /* A damaged stored AF level gives the same 10 mV, in TX and in DUPLEX. */
    instrument_settings s;
    uint8_t image[SETTINGS_IMAGE_SIZE];

    app_get_settings(&s);
    s.af_level = 300000; /* 30 V: beyond the generator */
    settings_to_image(&s, image);
    settings_from_image(image, &s);
    check_value(s.af_level, SETTINGS_AF_LEVEL_DAMAGED, "AF level beyond the generator is damaged");
    tx_set_settings(&s);
    check_value(tx_duplex_af_level(), 3162, "damaged AF level recalled behind 30 dB");
    tx_duplex_set_af_level_value(1000);
    tx_duplex_set_af_level_value(SETTINGS_AF_LEVEL_DAMAGED);
    check_value(tx_duplex_af_level(), 3162, "damaged AF level recalled in DUPLEX behind 30 dB");

    tx_store_af_attenuator(0);
    PRESS(KEY_RX);
    poll_all();
}

/* One line the instrument sends when addressed to talk, without its line end. */
static void gpib_read_line(char *out, size_t size)
{
    m.gpib_out_len = 0;
    m.gpib_line_done = false;
    m.gpib_addr_status = 0x02;
    m.gpib_isr2 |= 0x01;
    m.gpib_do_at = m.cpu.cycles + 100;
    for (int i = 0; i < 60000 && !m.gpib_line_done; i++)
        poll_all();
    for (int i = 0; i < 4; i++) /* an AR488 stops listening some time before it takes the talk address away */
        poll_all();
    m.gpib_addr_status = 0;
    m.gpib_isr2 |= 0x01;
    m.gpib_do_at = 0;
    for (int i = 0; i < 20; i++)
        poll_all();
    size_t len = m.gpib_out_len < size - 1 ? m.gpib_out_len : size - 1;
    memcpy(out, m.gpib_out, len);
    out[len] = 0;
    out[strcspn(out, "\r\n")] = 0;
}

/* Sends a line to the instrument and waits until it has taken and run it. */
static void gpib_send_line(const char *text)
{
    machine_gpib_send(&m, text);
    for (int i = 0; i < 100000 && m.gpib_in_pos < m.gpib_in_len; i++)
        poll_all();
    for (int i = 0; i < 200; i++)
        poll_all();
}

/* An EEPROM byte that holds the value already is not written again: STORE of the same settings, SE, EM and PO of a byte
 * as it is. The original writes all 45 bytes of a STORE each time, 10 ms each. */
static void test_eeprom_writes_only_changes(void)
{
    static uint8_t saved[sizeof m.eeprom];
    instrument_settings s;
    uint64_t writes;

    memcpy(saved, m.eeprom, sizeof saved);
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = 0;
    app_init();
    poll_all();
    app_get_settings(&s);
    s.rf_hz = 123450000u;
    check_value(settings_store(1, &s), 1, "STORE 01");
    writes = m.eeprom_writes;
    check_value(settings_store(1, &s), 1, "STORE 01 again");
    check_value((long)(m.eeprom_writes - writes), 0, "STORE of the same settings: no byte written");
    s.rf_hz = 123460000u;
    settings_store(1, &s);
    check_value(m.eeprom_writes - writes >= 1 && m.eeprom_writes - writes <= 4, 1,
                "STORE of a new frequency: its bytes only");

    machine_gpib_set_remote(&m, true);
    m.eeprom[PARAM_LEVEL_EMF - 0xF000u] = 0;
    writes = m.eeprom_writes;
    gpib_send_line("SEEM");
    gpib_send_line("SEEM");
    check_value((long)(m.eeprom_writes - writes), 1, "SE and EM twice: only the first EM written");
    writes = m.eeprom_writes;
    gpib_send_line("PO63160,1");  /* F6B8, as EM left it */
    check_value((long)(m.eeprom_writes - writes), 0, "PO of an EEPROM byte as it is: not written");
    gpib_send_line("PO63160,0");
    check_value((long)(m.eeprom_writes - writes), 1, "PO of an EEPROM byte that changes: written");
    machine_gpib_set_remote(&m, false);

    memcpy(m.eeprom, saved, sizeof saved);
    app_init();
    poll_all();
}

/* Without the line sync, from a fault on the video board, a screen write waits only so long and then goes on, with
 * the sync bit stuck low or high: 1000 reads of the status, SYNC_READS in hal_screen.c. */
static void test_screen_wait_without_sync(void)
{
    for (int high = 0; high < 2; high++) {
        uint32_t before;

        while (((hal_read(REG_STATUS) & 0x80u) != 0) != high)
            m.cpu.cycles++;
        before = m.io_reads[REG_STATUS - IO_BASE];
        bus_screen_wait();
        bus_screen_done();
        check_value((long)(m.io_reads[REG_STATUS - IO_BASE] - before), 1000 + high,
                    high ? "sync bit stuck high: the wait ends" : "sync bit stuck low: the wait ends");
    }
}

/* A number above 65535 is refused with a data error; the original counts on from 0, so that 130816 is FF00. A line
 * too long for the input buffer is dropped as a whole with the overflow bit, and the next line is taken again; the
 * original loses that one too. */
static void test_gpib_limits(void)
{
    enum { RAM_FF00 = 0xFF00 - 0xF800, ERROR_BITS = 0x2F };
    char line[200];

    app_init();
    poll_all();
    machine_gpib_set_remote(&m, true);
    m.ram[RAM_FF00] = 0;
    gpib_send_line("PO65280,90");
    check_value(m.ram[RAM_FF00], 90, "PO within range");
    check_value(machine_gpib_serial_poll(&m) & ERROR_BITS, 0, "PO within range: no error");
    gpib_send_line("PO130816,91");
    check_value(m.ram[RAM_FF00], 90, "an address above 65535 writes nothing");
    check_value(machine_gpib_serial_poll(&m) & ERROR_BITS, 0x28, "an address above 65535: data error");
    gpib_send_line("PG");
    gpib_send_line("PO65280,65628");
    check_value(m.ram[RAM_FF00], 90, "a value above 65535 writes nothing");
    check_value(machine_gpib_serial_poll(&m) & ERROR_BITS, 0x28, "a value above 65535: data error");
    gpib_send_line("PG");

    strcpy(line, "PO65280,92");
    memset(line + 10, ',', 134);
    line[144] = 0;
    gpib_send_line(line);
    check_value(m.ram[RAM_FF00], 90, "a line too long is dropped, its start too");
    check_value(machine_gpib_serial_poll(&m) & ERROR_BITS, 0x21, "a line too long: overflow");
    gpib_send_line("PG");
    gpib_send_line("PO65280,93");
    check_value(m.ram[RAM_FF00], 93, "the line after one too long");
    memset(line, ',', 118);
    strcpy(line + 118, "PO65280,94"); /* 128 characters before the LF fit */
    gpib_send_line(line);
    check_value(m.ram[RAM_FF00], 94, "a line of 128 characters");
    check_value(machine_gpib_serial_poll(&m) & ERROR_BITS, 0, "a line of 128 characters: no error");

    /* The serial port, as the AR488 part sends a line there: its last byte with EOI and no LF. */
    strcpy(line, "PO65280,95");
    memset(line + 10, ',', 140);
    line[150] = 0;
    for (size_t i = 0; line[i]; i++)
        gpib_serial_receive((uint8_t)line[i], line[i + 1] == 0);
    poll_all();
    check_value(m.ram[RAM_FF00], 94, "a line too long on the serial port, ended by EOI");
    for (const char *c = "PO65280,96"; *c; c++)
        gpib_serial_receive((uint8_t)*c, c[1] == 0);
    poll_all();
    check_value(m.ram[RAM_FF00], 96, "the next line on the serial port");
    machine_gpib_set_remote(&m, false);
    app_init();
    poll_all();
}

/* ER tells a controller which way a rejected RF level was out of range, typed in volts too. */
static void test_level_entry_errors(void)
{
    static const struct {
        const char *command;
        uint8_t error;
    } cases[] = {
        {"RGLV1000VL", ENTRY_ERROR_LEVEL_HIGH}, /* beyond any voltage the firmware takes */
        {"RGLV-50DM", ENTRY_ERROR_LEVEL_HIGH},  /* taken: ER keeps the last error */
        {"RGLV100VL", ENTRY_ERROR_LEVEL_HIGH},
        {"RGLV-200DM", ENTRY_ERROR_LEVEL_LOW},
        {"RGLV200DM", ENTRY_ERROR_LEVEL_HIGH},
        {"RGLV0.001UV", ENTRY_ERROR_LEVEL_LOW},
    };
    char line[32], expected[8];

    app_init();
    poll_all();
    machine_gpib_set_remote(&m, true);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        gpib_send_line(cases[i].command);
        gpib_send_line("ER");
        gpib_read_line(line, sizeof line);
        snprintf(expected, sizeof expected, "%u", cases[i].error);
        check_text(line, expected, cases[i].command);
    }
    check_text(readings_get(READING_GEN_LEVEL), "-50.0dBm", "RF level after the rejected entries");
    machine_gpib_set_remote(&m, false);
    app_init();
    poll_all();
}

static void copy_screen(char rows[SCREEN_ROWS][LINE_SIZE])
{
    FILE *tmp = tmpfile();

    machine_print_screen(&m, tmp);
    rewind(tmp);
    read_screen_lines(tmp, rows, SCREEN_ROWS);
    fclose(tmp);
}

/* RS brings back the whole screen after a controller has drawn its own, in every mode. */
static void test_restore_screen(void)
{
    static const struct {
        const char *name;
        const char *setup; /* space between the lines */
    } modes[] = {
        {"receiver test", "RX"},
        {"receiver test, field selected", "RX RGLV"},
        {"receiver test, scope", "RX SC"},
        {"transmitter test", "TX AGFR"},
        {"transmitter test, scope", "TX SC"},
        {"DUPLEX", "DX"},
        {"audio test", "RX AG"},
        {"audio test, scope", "RX AG SC"},
        {"HELP", "RX HP"},
        {"HELP, parameters", "RX HP XE"},
        {"TONES", "RX TN"},
        {"TONES, CCIR", "RX TN XB"},
    };
    char before[SCREEN_ROWS][LINE_SIZE], after[SCREEN_ROWS][LINE_SIZE];
    char line[32], settings[16][200];
    int count = 0;

    m.eeprom[PARAM_SN_DEFAULT - 0xF000] = 0; /* SINAD: S/N takes longer to come to rest */

    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++) {
        char setup[32], what[96];

        app_init();
        poll_all();
        machine_gpib_set_remote(&m, true);
        strcpy(setup, modes[i].setup);
        for (char *command = strtok(setup, " "); command; command = strtok(NULL, " "))
            gpib_send_line(command);
        copy_screen(before);
        gpib_send_line("SPBD1CSWR5,14,MESSAGE");
        gpib_send_line("DS");
        snprintf(what, sizeof what, "%s: a message on the screen", modes[i].name);
        check_row(14, "MESSAGE", what);
        gpib_send_line("RS");
        copy_screen(after);
        for (int row = 0; row < SCREEN_ROWS; row++) {
            if (strcmp(after[row], before[row])) {
                printf("FAIL: %s: row %d after RS is '%s', was '%s'\n", modes[i].name, row, after[row], before[row]);
                failures++;
            }
        }
        for (int n = 0; n < 3 && (help_active() || tones_active()); n++)
            gpib_send_line("XG"); /* RETURN, from a page first to the menu */
        check_value(help_active() || tones_active(), 0, "menu closed");
    }

    /* As the operating manual shows it for a halted instrument: RS ends HOLD too. */
    app_init();
    poll_all();
    machine_gpib_set_remote(&m, true);
    gpib_send_line("HD1CS");
    check_value(app_held(), 1, "HD1");
    gpib_send_line("RS");
    check_value(app_held(), 0, "RS ends HOLD");
    check_value(screen_has("HOLD"), 0, "no HOLD box after RS");

    /* A half-typed entry and a prompt end, the field stays selected. */
    gpib_send_line("RGFR12");
    check_row(2, "gen freq: 12 ", "half-typed frequency");
    gpib_send_line("RS");
    check_row(2, "gen freq: 300.00000MHz", "RS drops a half-typed frequency");
    gpib_send_line("ST1");
    check_row(0, "STORE1", "STORE prompt");
    gpib_send_line("RS");
    check_value(screen_has("STORE"), 0, "RS drops the STORE prompt");
    gpib_send_line("145MZ");
    check_text(readings_get(READING_GEN_FREQ), "145.00000MHz", "digits after RS are a frequency again");

    /* The readings stay readable: no NULL until the next measurement. */
    gpib_send_line("RD6");
    gpib_read_line(line, sizeof line);
    gpib_send_line("RSRD6");
    gpib_read_line(settings[0], sizeof settings[0]);
    check_value(line[0] >= '0' && line[0] <= '9', 1, "an AF level before RS");
    check_text(settings[0], line, "AF level right after RS");

    /* Nor does it make readings valid that were not: just after TX there is no power reading yet. */
    gpib_send_line("TX");
    for (int i = 0; i < 2000; i++)
        poll_all();
    check_value(readings_get(READING_POWER)[0] != 0, 1, "a power reading in the transmitter test");
    gpib_send_line("RX");
    gpib_send_line("TXRD2");
    gpib_read_line(line, sizeof line);
    gpib_send_line("RX");
    gpib_send_line("TXRSRD2");
    gpib_read_line(settings[0], sizeof settings[0]);
    check_text(line, "NULL", "power right after TX");
    check_text(settings[0], line, "power right after TX and RS");
    gpib_send_line("RX");

    /* The string from SV ends with RS: it also brings the instrument out of HOLD. */
    m.eeprom[0x6BB] = 0; /* DU allowed */
    gpib_send_line("SV");
    while (count < 16) {
        gpib_read_line(settings[count], sizeof settings[count]);
        if (!strcmp(settings[count++], "RS"))
            break;
    }
    check_text(settings[count - 1], "RS", "last line of SV");
    copy_screen(before);
    gpib_send_line("TX");
    gpib_send_line("HD1CS");
    for (int i = 0; i < count; i++)
        gpib_send_line(settings[i]);
    copy_screen(after);
    check_value(app_held(), 0, "SV string: not held");
    check_text(after[0], before[0], "SV string: title");
    check_text(after[2], before[2], "SV string: frequency");
    check_text(after[19], before[19], "SV string: bar chart scale");

    /* An increment stays selected, as in the original: digits after RS go there. */
    gpib_send_line("RXRGFRDI12");
    gpib_send_line("RS");
    gpib_send_line("1MZ");
    check_text(readings_get(READING_GEN_FREQ), "145.00000MHz", "frequency unchanged after RS in an increment");
    check_row(2, "INC:1MHz", "the increment takes the digits after RS");
    machine_gpib_set_remote(&m, false);

    /* The end of the overload warning does the same as RS, as in the original. */
    app_init();
    poll_all();
    PRESS(KEY_HOLD_DISPLAY);
    machine_set_overheat(&m, true);
    for (int i = 0; i < 5; i++)
        poll_all();
    check_value(overload_active(), 1, "overload warning shown");
    machine_set_overheat(&m, false);
    poll_all();
    check_value(app_held(), 0, "the overload warning ends HOLD");
    check_row(0, "RECEIVER TEST", "receiver test after the overload warning");
    PRESS(KEY_STORE, KEY_1);
    machine_set_overheat(&m, true);
    poll_all();
    machine_set_overheat(&m, false);
    poll_all();
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_MHZ);
    check_text(readings_get(READING_GEN_FREQ), "145.00000MHz", "no STORE prompt left after the overload warning");

    app_init();
    poll_all();
}

/* Settings sent while HELP or TONES is open take effect when it closes, as in the original. */
static void test_settings_wait_for_menu(void)
{
    static const struct {
        const char *name;
        const char *open;
    } menus[] = {
        {"HELP", "HP"},
        {"TONES", "TN"},
        {"self test", "HPXF"},
    };
    char lines[8][200], what[96];
    int count = 0;

    app_init();
    poll_all();
    machine_gpib_set_remote(&m, true);
    m.eeprom[0x6BB] = 0; /* DU allowed */
    gpib_send_line("RGFR145MZ");
    gpib_send_line("SV");
    while (count < 8) {
        gpib_read_line(lines[count], sizeof lines[count]);
        if (!strcmp(lines[count++], "RS"))
            break;
    }
    for (size_t i = 0; i < sizeof menus / sizeof menus[0]; i++) {
        gpib_send_line("RGFR300MZ");
        gpib_send_line(menus[i].open);
        for (int n = 0; n < count; n++)
            gpib_send_line(lines[n]);
        snprintf(what, sizeof what, "%s: still open after the settings", menus[i].name);
        check_value(help_active() || tones_active(), 1, what);
        snprintf(what, sizeof what, "%s: the settings wait", menus[i].name);
        check_text(readings_get(READING_GEN_FREQ), "300.00000MHz", what);
        for (int n = 0; n < 3 && (help_active() || tones_active()); n++)
            gpib_send_line("XG"); /* RETURN */
        snprintf(what, sizeof what, "%s: the settings after the menu", menus[i].name);
        check_text(readings_get(READING_GEN_FREQ), "145.00000MHz", what);
        check_row(0, "RECEIVER TEST", what);
    }

    /* A device clear drops them. */
    gpib_send_line("RGFR300MZ");
    gpib_send_line("HP");
    for (int n = 0; n < count; n++)
        gpib_send_line(lines[n]);
    app_init();
    poll_all();
    machine_gpib_set_remote(&m, true);
    gpib_send_line("HPXG");
    check_text(readings_get(READING_GEN_FREQ), "300.00000MHz", "settings dropped by a device clear");

    machine_gpib_set_remote(&m, false);
    app_init();
    poll_all();
}

/* As in the original, the GPIB indicators stay off the menus and come back when they close. */
static void test_no_indicators_over_menus(void)
{
    static const struct {
        const char *name;
        const char *open;
    } menus[] = {
        {"HELP", "HP"},
        {"TONES", "TN"},
        {"self test", "HPXF"},
        {"sequential tones", "TNXC"},
    };
    char line[32], what[96];

    for (size_t i = 0; i < sizeof menus / sizeof menus[0]; i++) {
        app_init();
        poll_all();
        machine_gpib_set_remote(&m, true);
        gpib_send_line(menus[i].open);
        gpib_send_line("RD27");
        gpib_read_line(line, sizeof line);
        poll_all();
        snprintf(what, sizeof what, "%s: no REM over the menu", menus[i].name);
        check_row_has(16, "rem", 0, what);
        snprintf(what, sizeof what, "%s: no LCL over the menu", menus[i].name);
        check_row_has(29, "LCL", 0, what);
        for (int n = 0; n < 3 && app_menu_open(); n++)
            gpib_send_line("XG"); /* RETURN */
        poll_all();
        snprintf(what, sizeof what, "%s: REM after the menu", menus[i].name);
        check_row_has(16, "rem", 1, what);
        snprintf(what, sizeof what, "%s: LCL after the menu", menus[i].name);
        check_row_has(29, "LCL", 1, what);
    }
    machine_gpib_set_remote(&m, false);
    app_init();
    poll_all();
}

/* After a change of demodulator, the last reading is not given in the new unit, not even over GPIB. */
static void test_mod_reading_after_demodulator_change(void)
{
    char line[32];

    app_init();
    run_us(5000000); /* the receiver, which goes back to where it is after power-on, has got there */
    machine_gpib_set_remote(&m, true);
    gpib_send_line("TXFM");
    for (int i = 0; i < 2000; i++)
        poll_all();
    gpib_send_line("RD4");
    gpib_read_line(line, sizeof line);
    check_value(strstr(line, "kHz") != NULL, 1, "FM reading in kHz");
    gpib_send_line("AMRD4RD9RD10");
    gpib_read_line(line, sizeof line);
    check_text(line, "NULL", "modulation level right after AM");
    gpib_read_line(line, sizeof line);
    check_text(line, "NULL", "positive peak right after AM");
    gpib_read_line(line, sizeof line);
    check_text(line, "NULL", "negative peak right after AM");
    for (int i = 0; i < 2000; i++)
        poll_all();
    gpib_send_line("RD4");
    gpib_read_line(line, sizeof line);
    check_value(strchr(line, '%') != NULL, 1, "AM reading in percent");
    machine_gpib_set_remote(&m, false);
    app_init();
    poll_all();
}

/* The registers a mode or the self test switches, which a device clear must set back. */
static const uint16_t mode_registers[] = {REG_ROUTING, REG_AF_FILTER, REG_RANGE_E3D, REG_RANGE_E3E, REG_ATTEN, REG_SYNTH_DATA};

/* A device clear starts the instrument afresh from any mode or menu, as the original does. */
static void test_device_clear_in_menus(void)
{
    static const struct {
        const char *name;
        uint8_t keys[8];
        uint8_t count;
        uint8_t menu;
        uint8_t (*open)(void); /* what must be open before the device clear, if it is known */
    } cases[] = {
        {"HELP", {KEY_HELP}, 1, 1, help_active},
        {"HELP shack", {KEY_HELP, KEY_1, KEY_3, KEY_3, KEY_7}, 5, 1, help_active},
        {"self test", {KEY_HELP, KEY_SCOPE}, 2, 1, selftest_active},
        /* The access keys work on the second parameter page, HELP again on it opens the menu. */
        {"calibration data menu", {KEY_HELP, KEY_BAR_CHART, KEY_HELP, KEY_2, KEY_9, KEY_5}, 6, 1, service_active},
        {"register menu", {KEY_HELP, KEY_BAR_CHART, KEY_HELP, KEY_2, KEY_9, KEY_5, KEY_TONES}, 7, 1, regmenu_active},
        {"TONES", {KEY_TONES}, 1, 1, tones_active},
        {"transmitter test", {KEY_TX}, 1, 0, NULL},
        {"audio test", {KEY_AF_GEN}, 1, 0, NULL},
        {"DUPLEX", {KEY_DUPLEX}, 1, 0, NULL},
        {"transmitter test, self test", {KEY_TX, KEY_HELP, KEY_SCOPE}, 3, 1, selftest_active},
    };
    uint8_t fresh[sizeof mode_registers / sizeof mode_registers[0]];
    char what[96];

    app_init();
    poll_all();
    for (size_t r = 0; r < sizeof fresh; r++)
        fresh[r] = m.io[mode_registers[r] - IO_BASE];
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        app_init();
        poll_all();
        press(cases[i].keys, cases[i].count);
        for (int n = 0; n < 50; n++)
            poll_all(); /* the self test switches its loop */
        if (cases[i].menu) {
            snprintf(what, sizeof what, "%s: open", cases[i].name);
            check_value(help_active() || tones_active(), 1, what);
        }
        if (cases[i].open) {
            snprintf(what, sizeof what, "%s: the menu itself is open", cases[i].name);
            check_value(cases[i].open(), 1, what);
        }
        app_init(); /* a device clear */
        poll_all();
        snprintf(what, sizeof what, "%s: closed by a device clear", cases[i].name);
        check_value(help_active() || tones_active() || selftest_active() || service_active() || regmenu_active(), 0,
                    what);
        snprintf(what, sizeof what, "%s: receiver test after a device clear", cases[i].name);
        check_row(0, "RECEIVER TEST", what);
        for (size_t r = 0; r < sizeof fresh; r++) {
            snprintf(what, sizeof what, "%s: %04X after a device clear", cases[i].name, mode_registers[r]);
            check_value(m.io[mode_registers[r] - IO_BASE], fresh[r], what);
        }
        snprintf(what, sizeof what, "%s: keys work after a device clear", cases[i].name);
        PRESS(KEY_TX);
        check_value(app_is_transmit(), 1, what);
    }
    app_init();
    poll_all();
}

/* Text from the host to the serial port; then the instrument runs long enough to answer. */
static void serial_send(const char *text, int polls)
{
    if (serial.in_pos == serial.in_len)
        serial.in_pos = serial.in_len = 0;
    memcpy(serial.in + serial.in_len, text, strlen(text));
    serial.in_len += strlen(text);
    for (int i = 0; i < polls; i++)
        poll_all();
}

/* What the instrument has sent to the host since the last call. */
static const char *serial_take(void)
{
    static char copy[SERIAL_SIZE];

    memcpy(copy, serial.out, serial.out_len + 1);
    serial.out_len = 0;
    serial.out[0] = 0;
    return copy;
}

static void check_serial(const char *text, const char *expected, const char *what)
{
    serial_send(text, 50);
    check_text(serial_take(), expected, what);
}

static void open_port_with_lines(void)
{
    serial_open();
    serial_send("++addr 6\rRD27\r", 0);
}

/* A program opens the serial port while a line from the GPIB board runs (here PO, which waits for
 * the EEPROM). Its first lines run at once, and their answers stay for it to read. */
static void test_serial_opened_during_bus_line(void)
{
    char expected[32];

    app_init();
    poll_all();
    serial_close();
    m.eeprom[0x6BB] = 0; /* PO allowed */
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    delay_hook = open_port_with_lines;
    gpib_send_line("PO63125,0"); /* F695, not used */
    check_value(delay_hook == 0, 1, "the port opened during the PO line");
    check_serial("++read eoi\r", expected, "answer to the first line after the port opened");
    serial_close();
    serial_send("", 2);
    app_init();
    poll_all();
}

/* The serial port acts as an AR488 adapter with the instrument on its bus. */
static void test_serial(void)
{
    char line[64], expected[80];

    app_init();
    poll_all();
    /* For comparison, before the serial port is open: then the GPIB board is ignored. */
    gpib_send_line("RD28");
    gpib_read_line(line, sizeof line);
    serial_open();
    serial_send("", 2);
    check_serial("++ver\r", "Marconi 2955 serial GPIB, AR488 compatible, ver. 1\r\n", "++ver");
    check_serial("++addr\r", "1\r\n", "default address, as an AR488");
    check_serial("++read_tmo_ms\r\n", "1200\r\n", "default time-out, CR LF ends one line");
    check_serial("++foo\r", "Unrecognized command\r\n", "unknown command");
    check_serial("++auto 7\r", "Invalid parameter\r\n", "auto out of range");
    check_serial("++addr 31\r", "Invalid parameter\r\n", "address out of range");
    check_serial("++addr 0\r++addr\r", "0\r\n", "address 0: the adapter has none of its own");
    check_serial("++spoll 0\r", "", "spoll at address 0");
    check_serial("++addr 1\r", "", "address 1 again");
    check_serial("++mode\r", "1\r\n", "controller mode");
    check_serial("++savecfg\r", "EEPROM not supported.\r\n", "savecfg");

    /* Nobody at address 1: the line is lost and a read ends without an answer. */
    check_serial("RD27\r++read eoi\r", "", "no instrument at address 1");
    check_value(gpib_variable_enabled(), 1, "still local");

    /* As private scripts set up the adapter: the instrument at its address 6. */
    check_serial("++auto 0\r++addr 6\r++eot_enable 0\r", "", "set-up");
    check_serial("++addr\r", "6\r\n", "address 6");
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    check_serial("RD27\r", "", "no answer without a read");
    check_value(gpib_variable_enabled(), 0, "remote after the first line");
    check_serial("++read eoi\r", expected, "RD27 read with EOI");
    check_serial("++read eoi\r", "", "nothing more to read");
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    check_serial("RD27\r++read 10\r", expected, "read up to LF");
    snprintf(expected, sizeof expected, "%s\r\n", line);
    check_serial("RD28\r++read\r", expected, "the same answer as over GPIB");

    char result[SELFTEST_TEXT_SIZE];

    /* A page comes one line per read, as each LF carries EOI. */
    check_serial("RD39\r++read eoi\r", "     RECEIVER TEST\r\n", "first line of RD39");
    check_serial("++read eoi\r", "     -------------\r\n", "second line of RD39");
    check_serial("PG\r", "", "PG empties the output");
    selftest_result_text(0, result);
    snprintf(expected, sizeof expected, "%s\r\n", result);
    check_serial("RD40\r++read eoi\r", expected, "first line of RD40");
    selftest_result_text(1, result);
    snprintf(expected, sizeof expected, "%s\r\n", result);
    check_serial("++read eoi\r", expected, "second line of RD40");
    check_serial("PG\r", "", "PG empties the output");
    check_serial("++read eoi\r", "", "nothing after PG");

    /* ++auto 1 reads after every line; ++auto 2 only after a query ending in '?'. */
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    check_serial("++auto 1\rRD27\r", expected, "auto read");
    check_serial("RX\r", "", "auto read without an answer");
    check_serial("++auto 2\rRD27\r", "", "auto 2 reads only after a query");
    check_serial("++read\r", expected, "the answer is still there");
    check_serial("++auto 0\r", "", "auto off");

    /* EOT character after the byte with EOI. */
    snprintf(expected, sizeof expected, "%s\r\n*", readings_get(READING_GEN_FREQ));
    check_serial("++eot_enable 1\r++eot_char 42\rRD27\r++read eoi\r", expected, "EOT character");
    check_serial("++eot_enable 0\r", "", "EOT off");

    /* With ++eoi 1 only EOI ends a read, not the character asked for, as on an AR488. */
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    check_serial("++eoi 1\rRD27\r++read 46\r", expected, "++eoi 1: EOI ends the read");
    check_serial("++eoi 0\r", "", "EOI off");

    /* With ETX as the end byte, ++eor 5 reads up to it. */
    snprintf(expected, sizeof expected, "%s\r\n\003", readings_get(READING_GEN_FREQ));
    check_serial("EX\rRD27\r++read eoi\r", expected, "EX: EOI with ETX");
    check_serial("LF\r", "", "LF again");

    /* Escaped plus signs make a data line out of what looks like a command. */
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    check_serial("\033+\033+RD27\r++read eoi\r", expected, "escaped ++ is data");

    /* Status byte: a syntax error, with and without a service request. */
    check_serial("QQ\r++spoll\r", "34\r\n", "spoll after a syntax error");
    check_serial("++spoll\r", "34\r\n", "error bits stay until a read");
    check_serial("++srq\r", "0\r\n", "no SRQ with SQ0");
    check_serial("SQ1\rQQ\r++srq\r", "1\r\n", "SRQ with SQ1");
    check_serial("++spoll 6\r", "98\r\n", "spoll of address 6 withdraws the request");
    check_serial("++srq\r", "0\r\n", "SRQ withdrawn");
    check_serial("QQ\r++spoll all\r", "SRQ:6,98\r\n\r\n", "spoll all");
    check_serial("++spoll 5\r", "", "no device at address 5");
    check_serial("PG\rSQ0\r", "", "status cleared");
    check_serial("++spoll\r", "0\r\n", "status byte 0");

    /* SK: a read waits for the key, up to its time-out. */
    check_serial("SK\r++read eoi\r", "", "waiting for a key");
    app_key(KEY_CODE(0, 1));
    check_serial("", "I\r\n", "the key pressed (code 2)");
    check_serial("++read_tmo_ms 100\rSK\r++read eoi\r", "", "waiting for a key again");
    serial_send("", 400); /* 160 ms */
    check_serial("++ver\r", "Marconi 2955 serial GPIB, AR488 compatible, ver. 1\r\n", "the read has timed out");
    app_key(KEY_CODE(0, 1)); /* the SK still waits */
    check_serial("PG\r", "", "drop the key");
    check_serial("++read_tmo_ms 1200\r", "", "time-out back");

    /* Remote state: GTL, LLO and REN. */
    check_serial("++loc\r", "", "loc");
    check_value(gpib_variable_enabled(), 1, "local after ++loc");
    check_serial("++llo\r", "", "llo");
    check_value(gpib_variable_enabled(), 0, "remote after ++llo");
    app_key(KEY_HELP);
    poll_all();
    check_value(gpib_variable_enabled(), 0, "HELP does nothing under local lockout");
    check_serial("++ren 0\r", "", "REN off");
    check_value(gpib_variable_enabled(), 1, "local without REN");
    check_serial("RD27\r", "", "a line without REN");
    check_value(gpib_variable_enabled(), 1, "still local without REN");
    check_serial("++ren 1\r++read eoi\r", expected, "the line got through");
    check_serial("RD27\r++read eoi\r", expected, "remote again");
    app_key(KEY_HELP);
    poll_all();
    check_value(gpib_variable_enabled(), 1, "HELP returns to local");

    /* Debug messages: the DG command. */
    check_serial("DG1\r", "", "DG1");
    check_value(debug_output_on, 1, "debug on");

    /* One controller at a time: while the serial port is open, the GPIB board is ignored.
     * Each port keeps its own SK. */
    check_serial("++loc\r", "", "local before GPIB");
    machine_gpib_set_remote(&m, true);
    machine_gpib_send(&m, "DG0SK");
    serial_send("", 200);
    check_value(debug_output_on, 1, "a GPIB line waits while the serial port is open");
    check_value(gpib_variable_enabled(), 1, "remote on GPIB does not count while the serial port is open");
    serial_close();
    serial_send("", 200);
    check_value(debug_output_on, 0, "the GPIB line runs once the serial port is closed");
    check_value(gpib_variable_enabled(), 0, "remote on GPIB counts again");
    serial_open();
    check_serial("++addr 6\rSK\r++read eoi\r", "", "SK over the serial port");
    app_key(KEY_CODE(0, 1));
    check_serial("", "I\r\n", "the key goes to the serial port");
    serial_close();
    poll_all();
    app_key(KEY_CODE(0, 1));
    poll_all();
    gpib_read_line(line, sizeof line);
    check_text(line, "I", "the SK from GPIB still has its key");
    machine_gpib_set_remote(&m, false);
    poll_all();
    serial_open();
    check_serial("++addr 6\r", "", "address 6 again");

    /* Device clear empties the output. */
    check_serial("RD27\r++clr\r++read eoi\r", "", "nothing after ++clr");

    /* The host takes a few bytes at a time. */
    serial.room = 3;
    serial_send("++ver\r", 100);
    check_text(serial_take(), "Marconi 2955 serial GPIB, AR488 compatible, ver. 1\r\n", "slow host");
    serial.room = 0;

    /* Closing the port ends the remote state; the adapter starts again with its defaults. */
    check_serial("RD27\r", "", "remote");
    check_value(gpib_variable_enabled(), 0, "remote before closing");
    serial_close();
    poll_all();
    check_value(gpib_variable_enabled(), 1, "local after closing the port");
    serial_open();
    check_serial("++addr 9\r++default\r++addr\r", "1\r\n", "++default: address 1");
    check_serial("++auto 1\r", "", "auto on before closing");
    serial_close();
    poll_all();
    serial_open();
    check_serial("++auto\r", "0\r\n", "defaults after opening the port");

    /* What a closed session left unread does not run in the next one. */
    check_serial("++addr 6\rSK\r++read\rRD27\r++addr 9\r", "", "a read waits for a key");
    serial_close();
    poll_all();
    serial_open();
    check_serial("++addr\r", "1\r\n", "the rest of the last session is dropped");
    check_value(gpib_variable_enabled(), 1, "SK of the last session gone");

    /* Closed and opened again between two polls, as under the overload warning. */
    check_serial("++auto 1\r++addr 6\rRD27\r", expected, "remote, auto on");
    check_value(gpib_variable_enabled(), 0, "remote before opening again");
    serial_close();
    serial_open();
    poll_all();
    check_value(gpib_variable_enabled(), 1, "local after opening the port again");
    check_serial("++auto\r++addr\r", "0\r\n1\r\n", "defaults after opening the port again");
    check_serial("++addr 6\rRD27\r", "", "an answer nobody reads");
    serial_close();
    serial_open();
    check_serial("++addr 6\r++read eoi\r", "", "the answer of the last session is gone");

    /* An entry error at the front panel belongs to the port in charge. */
    check_serial("++addr 6\r", "", "address 6");
    serial_close();
    poll_all();
    machine_gpib_set_remote(&m, true);
    gpib_send_line("SQ1");
    machine_gpib_serial_poll(&m);
    serial_open();
    poll_all();
    PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_9, KEY_9, KEY_9, KEY_DBM);
    poll_all();
    check_value(machine_gpib_serial_poll(&m), 0, "a local entry error raises no SRQ on GPIB");
    check_serial("++spoll\r", "", "nobody at address 1");
    check_serial("++addr 6\r++spoll\r", "0\r\n", "nor on the serial port, which is local");
    PRESS(KEY_DELETE, KEY_DELETE, KEY_DELETE);
    machine_gpib_set_remote(&m, false);
    check_serial("SQ0\r++loc\r", "", "SRQ off");

    /* With ++eos 3 and ++eoi 1, EOI comes with the last byte of the line, whatever its length. */
    for (size_t length = 126; length <= 128; length++) { /* the instrument takes no more */
        char text[300];

        memset(text, ' ', length);
        memcpy(text + length - 4, "RD27", 4);
        strcpy(text + length, "\r");
        check_serial("PG\r++eos 3\r++eoi 1\r", "", "EOI ends a line");
        check_serial(text, "", "a long line");
        snprintf(line, sizeof line, "line of %u characters with EOI", (unsigned)length);
        check_serial("++read eoi\r", expected, line);
        check_serial("++eos 0\r++eoi 0\r", "", "CR LF again");
    }
    char command[160];
    memset(command, ' ', sizeof command);
    memcpy(command, "++ver", 5);
    strcpy(command + 127, "\r");
    check_serial(command, "Marconi 2955 serial GPIB, AR488 compatible, ver. 1\r\n", "command of 127 characters");
    command[127] = ' ';
    strcpy(command + 128, "\r");
    check_serial(command, "", "a command of 128 characters is too long, as on an AR488");
    check_serial("++addr\r", "6\r\n", "the next command");

    /* A program that sends without a pause leaves the instrument time for its own work. */
    serial.stream = "RD27\r";
    serial.streamed = 0;
    serial.stream_limit = 100000;
    app_poll();
    check_value(serial.streamed > 0 && serial.streamed <= 250, 1, "one poll takes at most about 20 ms of bytes");
    for (int i = 0; i < 1000; i++)
        poll_all();
    check_value(serial.streamed > 1000, 1, "the stream goes on");
    serial.stream = NULL;
    check_serial("PG\r", "", "the end of the stream");
    serial_take();
    check_serial("++spoll\r", "0\r\n", "status after the stream");

    /* Verbose: echo and prompt, a new line before the answer to a ++ command as on an AR488. */
    check_serial("++verbose\r", "Verbose: ON\r\n> ", "verbose on");
    check_serial("++ver\r", "++ver\r\r\nMarconi 2955 serial GPIB, AR488 compatible, ver. 1\r\n> ", "verbose ++ver");
    check_serial("++verbose\r", "++verbose\r\r\nVerbose: OFF\r\n", "verbose off");

    serial_close();
    poll_all();
    app_init();
    poll_all();
}

/* Both keypad parsers take the same entries; parse_entry refuses what does not fit 32 bits. */
static void test_parse_entry(void)
{
    static const char *bad[] = {"", "-", ".", "1-", "1.2.3", "+1", "1e3"};
    int32_t whole;
    double number;

    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        uint8_t len = (uint8_t)strlen(bad[i]);

        check_value(parse_entry(bad[i], len, 10, &whole), 0, bad[i]);
        check_value(parse_entry_number(bad[i], len, &number), 0, bad[i]);
    }
    check_value(parse_entry("-12.5", 5, 100, &whole) && whole == -1250, 1, "-12.5 at 0.01");
    check_value(parse_entry_number("-12.5", 5, &number) && number == -12.5, 1, "-12.5 as a number");
    check_value(parse_entry("2147483647", 10, 1, &whole) && whole == 2147483647, 1, "largest entry");
    check_value(parse_entry("2147483648", 10, 1, &whole), 0, "entry beyond 32 bits");
    check_value(parse_entry_number("2147483648", 10, &number) && number == 2147483648.0, 1,
                "number beyond 32 bits");

    /* More decimals than the scale holds round to the nearest step instead of giving 0. */
    check_value(parse_entry("1.23456", 7, 10000, &whole) && whole == 12346, 1, "1.23456 kHz at 0.1 Hz");
    check_value(parse_entry("100.123456", 10, 100000, &whole) && whole == 10012346, 1,
                "100.123456 MHz at 10 Hz");
    check_value(parse_entry("1.23455", 7, 10000, &whole) && whole == 12346, 1, "a half step rounds up");
    check_value(parse_entry("-1.23455", 8, 10000, &whole) && whole == -12346, 1,
                "a negative half step rounds away from zero");
    check_value(parse_entry("0.04", 4, 10, &whole) && whole == 0, 1, "less than half a step is 0");
    /* Too big for 32 bits once scaled: refused, not wrapped round. */
    check_value(parse_entry("43000", 5, 100000, &whole), 0, "43000 MHz at 10 Hz");
    check_value(parse_entry("-21475", 6, 100000, &whole), 0, "-21475 MHz at 10 Hz");
    check_value(parse_entry("21474.83647", 11, 100000, &whole) && whole == INT32_MAX, 1,
                "the largest value at 10 Hz");

    /* Any number of decimals, and no reading or writing past a buffer. */
    char text[24];
    put_fixed(text, 5u, 12);
    check_text(text, "0.000000000005", "5 with 12 decimals");
    put_fixed(text, UINT32_MAX, 2);
    check_text(text, "42949672.95", "the largest value with 2 decimals");
    put_fixed(text, 0u, 0);
    check_text(text, "0", "0 without decimals");
    put_fixed(text, 7u, 3);
    check_text(text, "0.007", "7 with 3 decimals");

    /* round_scaled stays within 32 bits, as the processor of the board converts. */
    check_value(round_scaled(2.45, 10.0), 25, "2.45 at 0.1");
    check_value(round_scaled(-3.0, 10.0), 0, "a negative value gives 0");
    check_value(round_scaled(1.0e10, 1.0), (long)UINT32_MAX, "too large gives the largest value");
    check_value(round_scaled(NAN, 1.0), 0, "not a number gives 0");
}

/* The level of the sub-audible tone takes only the unit of the generator's modulation kind, nothing
 * below 0 and no AM depth above 99 %. Another modulation kind switches the tone off, as in the
 * original. The soft keys: TX is SUB-AUDIBLE in the menu, TONES is MOD LEVEL, SCOPE sends the tone and
 * HOLD DISPLAY returns. */
static void test_sat_entry(void)
{
    app_init();
    poll_all();
    PRESS(KEY_TONES, KEY_TX, KEY_TONES);
    PRESS(KEY_MINUS, KEY_5, KEY_HZ);
    check_value((long)app_sat_level(), 5000, "FM: -5 Hz refused, 500 Hz kept");
    check_row(11, "-5", "FM: -5 Hz stays as an entry");
    PRESS(KEY_DELETE, KEY_DELETE, KEY_2, KEY_5, KEY_AM_PERCENT);
    check_value((long)app_sat_level(), 5000, "FM: % does not suit");
    PRESS(KEY_PM);
    check_value((long)app_sat_level(), 5000, "FM: rad does not suit");
    PRESS(KEY_HZ);
    check_value((long)app_sat_level(), 250, "FM: 25 Hz");
    PRESS(KEY_TONES, KEY_3, KEY_KHZ);
    check_value((long)app_sat_level(), (long)SAT_LEVEL_MAX, "FM: 3 kHz sets the most, 2.55 kHz");
    PRESS(KEY_SCOPE, KEY_HOLD_DISPLAY);
    check_value(app_sat_on() && !tones_active(), 1, "tone on, back on the receiver screen");

    /* The same kind keeps the tone, another one switches it off. */
    PRESS(KEY_SET_MOD, KEY_LEVEL, KEY_2, KEY_KHZ);
    check_value(app_sat_on(), 1, "FM deviation typed: the tone stays");
    PRESS(KEY_SET_MOD, KEY_LEVEL, KEY_3, KEY_0, KEY_AM_PERCENT);
    check_value(app_sat_on(), 0, "AM typed: the tone is off");
    check_value((long)app_sat_level(), 0, "AM typed: 2.55 kHz is no AM depth, so 0 %");

    PRESS(KEY_TONES, KEY_TX, KEY_TONES);
    PRESS(KEY_1, KEY_5, KEY_0, KEY_AM_PERCENT);
    check_value((long)app_sat_level(), 0, "AM: 150 % refused");
    PRESS(KEY_DELETE, KEY_DELETE, KEY_DELETE, KEY_4, KEY_0, KEY_HZ);
    check_value((long)app_sat_level(), 0, "AM: Hz does not suit");
    PRESS(KEY_AM_PERCENT);
    check_value((long)app_sat_level(), 40, "AM: 40 %");
    PRESS(KEY_HOLD_DISPLAY);

    PRESS(KEY_SET_MOD, KEY_LEVEL, KEY_2, KEY_PM);
    PRESS(KEY_TONES, KEY_TX, KEY_TONES, KEY_1, KEY_KHZ);
    check_value((long)app_sat_level(), 40, "PM: kHz does not suit");
    PRESS(KEY_PM);
    check_value((long)app_sat_level(), 10000, "PM: 1 rad");
    PRESS(KEY_HOLD_DISPLAY);
    app_init();
    poll_all();
}

/* A millivolt scale on the scope narrows the voltmeter's ranges. No path may keep a range from
 * before: the notch path takes the volts path's range over, and read past the table of switch
 * settings with it. */
static void test_scope_scale_ranges(void)
{
    uint8_t values[4], sn_default = m.eeprom[PARAM_SN_DEFAULT - 0xF000u];

    m.eeprom[PARAM_SN_DEFAULT - 0xF000u] = 0; /* SINAD */
    app_init();
    m.af_model = true;
    m.af_volts = 20.0;
    m.af_notch_volts = 0.2;
    m.status_in = 0x04;
    for (int i = 0; i < 2000; i++)
        poll_all();
    meter_debug(values);
    check_value(values[1] > 5u, 1, "20 V: the volts path above the millivolt scales' top range");
    meter_set_scope_limits(1);
    meter_debug(values);
    check_value(values[1] <= 5u && values[3] <= 5u, 1, "millivolt scale: both paths within its ranges");
    for (int i = 0; i < 500; i++) {
        poll_all();
        meter_debug(values);
        if (values[1] > 5u || values[3] > 6u) { /* the notch path may step one beyond */
            check_value(values[3], 6, "millivolt scale: a range beyond the table");
            break;
        }
    }
    meter_clear_scope_limits();
    m.af_model = false;
    m.eeprom[PARAM_SN_DEFAULT - 0xF000u] = sn_default;
    app_init();
    poll_all();
}

/* Typed on the keys: a value too big for the field stays on the screen as an entry, and one with
 * more decimals than the field holds is rounded. */
static void test_typed_values(void)
{
    instrument_settings s;

    app_init();
    poll_all();
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_4, KEY_3, KEY_0, KEY_0, KEY_0, KEY_MHZ);
    poll_all();
    app_get_settings(&s);
    check_value((long)s.rf_hz, 300000000L, "43000 MHz refused: the generator stays at 300 MHz");
    check_row(2, "43000", "43000 MHz refused: the entry stays");

    PRESS(KEY_DELETE, KEY_DELETE, KEY_DELETE, KEY_DELETE, KEY_DELETE);
    PRESS(KEY_1, KEY_0, KEY_0, KEY_POINT, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_MHZ);
    poll_all();
    app_get_settings(&s);
    check_value((long)s.rf_hz, 100123450L, "100.123456 MHz: rounded to 50 Hz, the generator's step");

    PRESS(KEY_SET_MOD, KEY_LEVEL, KEY_1, KEY_POINT, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_KHZ);
    poll_all();
    app_get_settings(&s);
    /* 1.2346 kHz, then down to the 25 Hz step of the DAC, as the original shows it too. */
    check_value((long)s.deviation, 12250L, "1.23456 kHz of deviation: 1.225 kHz, not 0");
    app_init();
    poll_all();
}

/* Before a firmware update, in TX where the AF generator runs: the most attenuation with the
 * socket and power range bits left alone, the fourth 10 dB pad in, no modulation and no audio,
 * and the notice on the screen. */
static void test_firmware_update(void)
{
    PRESS(KEY_TX);
    poll_all();
    uint8_t switching = m.io[REG_ATTEN - IO_BASE] & 0x1Fu;

    app_firmware_update();
    check_value(m.io[REG_ATTEN - IO_BASE], 0xE0 | switching, "attenuators for a firmware update");
    check_value(m.io[REG_SYNTH_DATA - IO_BASE] & 0x80, 0, "fourth pad for a firmware update");
    check_value(m.io[REG_LEVEL_DAC_LOW - IO_BASE] & 0x0F, 7, "modulation output for a firmware update");
    check_value(m.io[REG_AF_LEVEL - IO_BASE], 0, "AF oscillator level for a firmware update");
    check_value(m.io[REG_MOD_LEVEL - IO_BASE], 0, "1 kHz source level for a firmware update");
    check_value(m.io[REG_AF_RANGE_DAC - IO_BASE], 0, "AF generator output for a firmware update");
    check_value(m.leds & 0xE0, 0, "modulation LEDs for a firmware update");
    check_row(2, "firmware update", "title for a firmware update");
    check_row(5, "THE PROCESSOR WAITS IN ITS USB BOOT", "notice for a firmware update");
    check_row(13, "OR UNPLUG USB AND SWITCH OFF AND ON.", "last line for a firmware update");

    app_init();
    poll_all();
}

/* HOLD DISPLAY held while switching on asks for the boot loader, with the generator parked
 * and the notice shown. Another key, or none, does not. */
static void test_power_on_boot_loader(void)
{
    m.key_row = m.key_col = -1;
    app_power_on();
    poll_all();
    m.key_row = 2; /* HELP held */
    m.key_col = 0;
    m.key_irq = true;
    app_power_on();
    poll_all();
    check_value(boot_loader_calls, 0, "boot loader without HOLD DISPLAY held at power-on");

    m.key_row = 5; /* HOLD DISPLAY held */
    m.key_col = 0;
    m.key_irq = true;
    app_power_on();
    check_value(boot_loader_calls, 1, "boot loader with HOLD DISPLAY held at power-on");
    check_value(boot_loader_atten & 0xE0, 0xE0, "attenuators when the boot loader starts");
    check_value(boot_loader_notice, 1, "notice when the boot loader starts");

    m.key_row = m.key_col = -1;
    keys_rearm();
    app_init();
    poll_all();
}

/*
 * ---- the real-time model ------------------------------------------------------------------
 *
 * These tests check emu/realtime.c itself. They write and read the registers of a machine without
 * firmware, so that the time between two accesses is the one the test chooses.
 */
#define BENCH_SEEDS 20u        /* how many random states at power-on are tried */
#define ADC_FIRST 0xE800u      /* write to one of four addresses: start; read: result */
#define ADC_PEAK 0u
#define ADC_RMS_INPUT 2u
#define ADC_SCOPE_SHIFT 3u     /* the input that follows nothing but the script */

static machine bench;

static void bench_power_on(uint32_t seed)
{
    machine_init(&bench);
    machine_set_realtime(&bench, true, seed);
}

static void bench_wait(double us) { bench.cpu.cycles += (uint64_t)(us * (MACHINE_CPU_HZ / 1e6) + 0.5); }
static void bench_write(uint16_t addr, uint8_t value) { bench.cpu.write(&bench, addr, value); }
static uint8_t bench_read(uint16_t addr) { return bench.cpu.read(&bench, addr); }

static machine_state bench_state(void)
{
    machine_state state;

    machine_get_state(&bench, &state);
    return state;
}

static void check_near(double got, double expected, double tolerance, const char *what)
{
    if (got < expected - tolerance || got > expected + tolerance) {
        printf("FAIL: %s: %g, expected %g +- %g\n", what, got, expected, tolerance);
        failures++;
    }
}

static void bench_adc_start(uint8_t input) { bench_write((uint16_t)(ADC_FIRST + input), 0); }

static uint8_t bench_convert(uint8_t input)
{
    bench_adc_start(input);
    bench_wait(300);
    return bench_read(ADC_FIRST);
}

static void test_model_adc(void)
{
    bench_power_on(1);
    bench.adc[ADC_SCOPE_SHIFT] = 100;
    check_value(bench_convert(ADC_SCOPE_SHIFT), 100, "model: a conversion");
    bench.adc[ADC_SCOPE_SHIFT] = 200;
    bench_adc_start(ADC_SCOPE_SHIFT);
    bench.adc[ADC_SCOPE_SHIFT] = 50;
    bench_wait(280);
    check_value(bench_read(ADC_FIRST), 100, "model: read before the end, the ADC gives the value before");
    bench_wait(20);
    check_value(bench_read(ADC_FIRST), 200, "model: the ADC converts what it had at the start");
    /* Started again and again before the end, it never gets to a new value. */
    for (int i = 0; i < 50; i++) {
        bench_adc_start(ADC_SCOPE_SHIFT);
        bench_wait(100);
    }
    check_value(bench_read(ADC_FIRST), 200, "model: an aborted conversion leaves the value before");
    bench_wait(200);
    check_value(bench_read(ADC_FIRST), 50, "model: the last of the starts");

    realtime_counts counts = bench_state().counts;
    check_value(counts.conversions, 52, "model: conversions counted");
    check_value(counts.aborted, 49, "model: aborted conversions counted");
    check_value(counts.read_unfinished, 2, "model: early reads counted");
    bench_adc_start(ADC_RMS_INPUT);
    bench_write(REG_RANGE_E3D, 0x02);
    check_value(bench_state().counts.switched, 1, "model: switched while converting");
}

static int bench_settled(void) { return (bench_read(REG_STATUS) & 0x04) != 0; }

static void test_model_settling(void)
{
    bench_power_on(1);
    bench_write(REG_AF_FILTER, 0);
    bench_wait(64900);
    check_value(bench_settled(), 0, "model: settled before 65 ms");
    bench_read(REG_AF_FILTER); /* a read starts the time again as well */
    bench_wait(64900);
    check_value(bench_settled(), 0, "model: settled 65 ms after the first of two accesses");
    bench_wait(200);
    check_value(bench_settled(), 1, "model: settled after 65 ms");

    /* The voltmeter itself: 1 V at AF INPUT, in the range with 5 mV per ADC step. */
    bench_write(REG_RANGE_E3E, 0xA0);
    bench_write(REG_RANGE_E3D, 0x4C);
    machine_set_af_input(&bench, 1.0, 1000.0, 40.0);
    bench_wait(1000);
    check_near(bench_convert(ADC_RMS_INPUT), 80, 10, "model: voltmeter 1 ms after the signal");
    bench_wait(64000);
    check_value(bench_convert(ADC_RMS_INPUT), 200, "model: voltmeter after 65 ms");
    machine_set_af_input(&bench, 0.0, 0.0, 40.0);
    bench_wait(20000);
    check_near(bench_convert(ADC_RMS_INPUT), 37, 5, "model: voltmeter 20 ms after the end of the signal");
    bench_wait(45000);
    check_value(bench_convert(ADC_RMS_INPUT), 0, "model: voltmeter 65 ms after the end of the signal");
    machine_set_af_input(&bench, 1.0, 1000.0, 40.0);
    bench_write(REG_RANGE_E3E, 0xB0);
    bench_wait(65000);
    check_value(bench_convert(ADC_RMS_INPUT), 0, "model: voltmeter connected to nothing");
}

static void bench_timer_register(uint8_t pointer, uint16_t value)
{
    bench_write(REG_TIMER_CONTROL, pointer);
    bench_write(REG_TIMER_DATA, (uint8_t)value);
    bench_write(REG_TIMER_DATA, (uint8_t)(value >> 8));
}

#define BENCH_GATE_US 100000.0

/* Counter 2 of the Am9513 for a gate of 1000 x 100 us, the RF counter without prescaler and pad, and
 * 20 mW of 10 MHz at the N socket. */
static void bench_rf_counter(uint32_t seed)
{
    bench_power_on(seed);
    bench_write(REG_TIMER_CONTROL, 0xFF);  /* reset */
    bench_timer_register(0x17, 0x8AC0);    /* master mode: 10 kHz at FOUT */
    bench_timer_register(0x02, 0x0242);    /* counter 2: mode G */
    bench_timer_register(0x0A, 2);         /* LOAD */
    bench_timer_register(0x12, 1000);      /* HOLD */
    bench_write(REG_TIMER_CONTROL, 0xEA);  /* output high, the gate is closed */
    bench_write(REG_TIMER_CONTROL, 0x42);  /* load */
    bench_write(REG_STATUS, 0x01);         /* clock on */
    bench_write(REG_RF_CONTROL, 0x0C);
    bench_write(REG_ATTEN, 0x18);
    machine_set_rf_input(&bench, 10000000, 20.0, false);
}

static void bench_start_gate(void)
{
    bench_write(REG_RF_SELECT, 0xF0); /* clears the RF counter */
    bench_write(REG_RF_SELECT, 0x00);
    bench_write(REG_TIMER_CONTROL, 0x22);
}

static int bench_gate_done(void) { return (bench_read(REG_TIMER_CONTROL) & 0x04) != 0; }

static long bench_rf_count(void)
{
    long count = 0, weight = 1;

    for (uint8_t digit = 0; digit < RF_DIGITS; digit++, weight *= 10) {
        bench_write(REG_RF_SELECT, (uint8_t)(digit << 4));
        count += (bench_read(REG_RF_DATA) & 0x0F) * weight;
    }
    return count;
}

static void test_model_rf_counter(void)
{
    bench_rf_counter(1);
    bench_start_gate();
    check_value(bench_gate_done(), 1, "model: right after the start the status still says done");
    bench_wait(400);
    check_value(bench_gate_done(), 0, "model: the gate opens");
    bench_wait(BENCH_GATE_US - 1000);
    check_value(bench_gate_done(), 0, "model: the gate stays open");
    bench_wait(1000);
    check_value(bench_gate_done(), 1, "model: the gate closes");
    check_value(bench_rf_count(), 1000000, "model: 10 MHz for 0.1 s");
    check_value(bench_state().gate_running, 0, "model: counter 2 stops by itself");
    check_value(bench_state().counts.gate_restarts, 0, "model: starts while it was running");

    bench_write(REG_RF_CONTROL, 0x08);
    bench_start_gate();
    bench_wait(BENCH_GATE_US + 500);
    check_value(bench_rf_count(), 250000, "model: the prescaler divides by 4");

    /* Behind the 20 dB pad there is too little to count right. */
    bench_write(REG_RF_CONTROL, 0x0C);
    bench_start_gate();
    bench_wait(BENCH_GATE_US / 2);
    bench_write(REG_RF_CONTROL, 0x04);
    bench_wait(BENCH_GATE_US / 2 + 500);
    check_near(bench_rf_count(), 1500000, 15000, "model: the pad goes in during the gate");
    bench_start_gate();
    bench_wait(BENCH_GATE_US + 500);
    check_value(bench_rf_count(), 2000000, "model: the pad is in");
}

/* Started again as long as the status still says "done", counter 2 gets a start during the overflow
 * that opens the gate. Then the gate opens twice, and in the end it stays open. */
static void test_model_gate_restart(void)
{
    for (uint32_t seed = 1; seed <= BENCH_SEEDS; seed++) {
        bench_rf_counter(seed);
        bench_wait(seed * 7);
        bench_start_gate();
        while (bench_gate_done()) {
            bench_wait(20);
            bench_start_gate();
        }
        bench_wait(BENCH_GATE_US * 1.5);
        check_value(bench_state().gate_open, 0, "model: between the two gates");
        bench_wait(BENCH_GATE_US * 100);
        check_value(bench_state().gate_open, 1, "model: the gate after a start in the overflow");
        check_value(bench_state().gate_running, 0, "model: counter 2 after a start in the overflow");
        check_value(bench_gate_done(), 0, "model: the status never says done again");
    }

    /* Every state a script can ask for, after a second without another start. */
    static const struct {
        gate_state state;
        int open, open_later, running_later;
    } states[] = {
        {GATE_STOPPED_OPEN, 1, 1, 0}, {GATE_DELAY, 0, 0, 0}, {GATE_FIRST_TC, 0, 0, 0},
        {GATE_SECOND_TC, 1, 0, 0}, {GATE_OPEN, 1, 0, 0}, {GATE_STOPPED_CLOSED, 0, 0, 0},
    };
    for (size_t i = 0; i < sizeof states / sizeof states[0]; i++) {
        bench_rf_counter(1);
        machine_set_gate(&bench, states[i].state);
        check_value(bench_state().gate_open, states[i].open, "model: gate in a state from the script");
        bench_wait(1000000);
        check_value(bench_state().gate_open, states[i].open_later, "model: gate a second later");
        check_value(bench_state().gate_running, states[i].running_later, "model: counter 2 a second later");
    }
}

/* A start that does not trust the state of the counter: it stops it, loads it, sets the output high and
 * clears the count, all with the clock off. */
static void bench_whole_start(int loads)
{
    bench_write(REG_STATUS, 0x00);
    bench_write(REG_TIMER_CONTROL, 0xC2);
    while (loads--)
        bench_write(REG_TIMER_CONTROL, 0x42);
    bench_write(REG_TIMER_CONTROL, 0xEA);
    bench_write(REG_RF_SELECT, 0xF0);
    bench_write(REG_RF_SELECT, 0x00);
    bench_write(REG_TIMER_CONTROL, 0x22);
    bench_write(REG_STATUS, 0x01);
}

/* With two loads this start works from every state. After a normal measurement the counter stands at 1,
 * where a load only takes it into its overflow. With one load the gate therefore opens a second time
 * and stays open. */
static void test_model_gate_whole_start(void)
{
    for (gate_state state = GATE_STOPPED_OPEN; state <= GATE_STOPPED_CLOSED; state++) {
        bench_rf_counter(1);
        machine_set_gate(&bench, state);
        bench_wait(5000);
        bench_whole_start(2);
        bench_wait(BENCH_GATE_US - 1000);
        check_value(bench_gate_done(), 0, "model: the gate after a whole start");
        bench_wait(1500);
        check_value(bench_rf_count(), 1000000, "model: the count after a whole start");
        bench_wait(BENCH_GATE_US * 3);
        check_value(bench_gate_done(), 1, "model: a whole start ends with the gate closed");
    }
    bench_rf_counter(1);
    bench_start_gate();
    bench_wait(BENCH_GATE_US + 500);
    bench_whole_start(1);
    bench_wait(BENCH_GATE_US * 4);
    check_value(bench_gate_done(), 0, "model: a whole start with one load");
}

/*
 * The dividers of the RF synthesizer. A write to E001 with bit 4 low shifts a digit into the FIFO of
 * the coarse divider, with bit 5 low into the fine one, and bit 6 low enables the read cycle.
 */
#define SHIFT_COARSE 0x10u
#define SHIFT_FINE 0x20u
#define LONG_PULSE_US 78.0
#define BUS_PULSE_US 3.6       /* as fast as the board writes */
#define ENABLE_US 500.0

static void bench_shift(uint8_t digit, uint8_t line, double pulse_us)
{
    bench_write(REG_SYNTH_DATA, (uint8_t)(0xF0u | digit));
    bench_wait(pulse_us < 13.0 ? pulse_us : 13.0);
    bench_write(REG_SYNTH_DATA, (uint8_t)((0xF0u & ~line) | digit));
    bench_wait(pulse_us);
}

static void bench_enable(double us)
{
    bench_write(REG_SYNTH_DATA, 0xB0);
    bench_wait(us);
    bench_write(REG_SYNTH_DATA, 0xF0);
}

/* Empties the FIFOs and leaves one digit in each, as the original does when switched on. */
static void bench_prepare_dividers(void)
{
    bench_enable(10000);
    bench_wait(10000);
    for (int i = 0; i < 8; i++)
        bench_shift(0x1, SHIFT_COARSE, LONG_PULSE_US);
    for (int i = 0; i < 8; i++)
        bench_shift(0xA, SHIFT_FINE, LONG_PULSE_US);
    bench_enable(ENABLE_US);
    bench_wait(300);
}

/* Shifts the digits of a frequency of the oscillator into the FIFOs. */
static void bench_shift_frequency(long hz, double pulse_us)
{
    const uint8_t coarse[7] = {0, (uint8_t)(hz / 10000 % 10), (uint8_t)(hz / 100000 % 10),
                               (uint8_t)(hz / 1000000 % 10), (uint8_t)(hz / 10000000 % 10),
                               (uint8_t)(hz / 100000000), 1};
    const uint8_t fine[7] = {(uint8_t)(hz / 100 % 10), (uint8_t)(hz / 1000 % 10), 0xB, 0, 0, 0, 0xA};

    for (int i = 0; i < 7; i++) {
        bench_shift(coarse[i], SHIFT_COARSE, pulse_us);
        bench_shift(fine[i], SHIFT_FINE, pulse_us);
    }
}

/* Loads a frequency, waits until the read cycle is over, and says whether it arrived. */
static int bench_load_dividers(long hz, double pulse_us, double enable_us)
{
    bench_shift_frequency(hz, pulse_us);
    bench_enable(enable_us);
    bench_wait(3000);

    machine_state state = bench_state();
    return state.generator_locked && state.generator_hz == hz / 2.0; /* band 40: half the oscillator */
}

/* How many of three frequencies arrive for each of the seeds, with or without the sequence at power-on. */
static int bench_count_loads(int prepare, double pulse_us, double enable_us)
{
    static const long hz[] = {600000000, 712345600, 798987600};
    int arrived = 0;

    for (uint32_t seed = 1; seed <= BENCH_SEEDS; seed++) {
        bench_power_on(seed);
        bench_write(REG_SYNTH_BAND, 0x40);
        if (prepare)
            bench_prepare_dividers();
        bench_wait(3000);
        for (size_t i = 0; i < sizeof hz / sizeof hz[0]; i++)
            arrived += bench_load_dividers(hz[i], pulse_us, enable_us);
    }
    return arrived;
}

static void test_model_dividers(void)
{
    check_value(bench_count_loads(1, LONG_PULSE_US, ENABLE_US), 3 * BENCH_SEEDS, "model: frequencies loaded as the original does");
    check_value(bench_count_loads(0, LONG_PULSE_US, ENABLE_US), 0, "model: frequencies without the sequence at power-on");
    check_value(bench_count_loads(1, BUS_PULSE_US, ENABLE_US), 0, "model: frequencies with short shift pulses");
    check_value(bench_count_loads(1, LONG_PULSE_US, BUS_PULSE_US), 0, "model: frequencies with a short enable");

    /* An enable of more than one read cycle puts every later load out of step, until the FIFOs are
     * prepared again. */
    bench_power_on(1);
    bench_write(REG_SYNTH_BAND, 0x40);
    bench_prepare_dividers();
    check_value(bench_load_dividers(600000000, LONG_PULSE_US, ENABLE_US), 1, "model: a first frequency");
    bench_load_dividers(700000000, LONG_PULSE_US, 2000);
    check_value(bench_load_dividers(650000000, LONG_PULSE_US, ENABLE_US), 0, "model: after an enable of 2 ms");
    check_value(bench_load_dividers(652000000, LONG_PULSE_US, ENABLE_US), 0, "model: later after an enable of 2 ms");
    bench_prepare_dividers();
    check_value(bench_load_dividers(650000000, LONG_PULSE_US, ENABLE_US), 1, "model: the FIFOs prepared again");

    /* The read cycle takes up to 1.6 ms from the enable. A load as long as the original's may follow at
     * once; the digits of a shorter one are read in the cycle before. */
    bench_shift_frequency(600000000, LONG_PULSE_US);
    bench_enable(ENABLE_US);
    check_value(bench_load_dividers(700000000, LONG_PULSE_US, ENABLE_US), 1, "model: two loads without a pause");
    bench_shift_frequency(600000000, LONG_PULSE_US);
    bench_enable(ENABLE_US);
    check_value(bench_load_dividers(700000000, 20.0, ENABLE_US), 0, "model: a short load right behind another");
}

#define PLL_LATCHES 7u

/* An MC145145 divides its oscillator by n and the reference by r. A word has the number of a latch and
 * the four bits for it. */
static uint8_t bench_pll_word(unsigned latch, unsigned n, unsigned r)
{
    unsigned bits = latch < 4 ? n >> 4 * latch : r >> 4 * (latch - 4);

    return (uint8_t)(latch << 4 | (bits & 0x0Fu));
}

/* Programs the receiver's oscillator to 10 MHz + 625 kHz * n / r: each word on E005 is taken over by
 * bit 0 of E006 while bit 4 keeps the RF counter off these lines. */
static void bench_tune(unsigned n, unsigned r, uint8_t control)
{
    for (unsigned latch = 0; latch < PLL_LATCHES; latch++) {
        bench_write(REG_RF_SELECT, bench_pll_word(latch, n, r));
        bench_write(REG_RF_CONTROL, control | 0x11);
        bench_write(REG_RF_CONTROL, control | 0x10);
    }
}

#define BENCH_RECEIVER_US 3000000 /* until the receiver's oscillator stands still, also after its longest way */

/* The hold register of counter 3; with save, the running count is copied to it first. */
static uint16_t bench_period(int save)
{
    if (save)
        bench_write(REG_TIMER_CONTROL, 0xA4);
    bench_write(REG_TIMER_CONTROL, 0x13);
    uint8_t low = bench_read(REG_TIMER_DATA);
    return (uint16_t)(low | bench_read(REG_TIMER_DATA) << 8);
}

static void test_model_receiver(void)
{
    int changes = 0;

    bench_power_on(1);
    bench_write(REG_ATTEN, 0x18);
    bench_write(REG_AF_FILTER, 0x82);  /* FM; lowest range of the power meter */
    bench_write(REG_RANGE_E3D, 0x80);
    bench_write(REG_RANGE_E3E, 0x10);  /* the demodulated signal, 0.1 kHz per ADC step */
    machine_set_rf_input(&bench, 145500000, 20.0, false);
    machine_set_rf_modulation(&bench, 3.0, 1000.0);
    check_value(bench_state().receiver_tuned, 0, "model: the receiver before it is programmed");

    bench_tune(2590, 500, 0x08); /* 13.2375 MHz; the 11th harmonic is 112.5 kHz above the signal */
    check_value(bench_state().receiver_tuned, 0, "model: the receiver just programmed");
    check_value(bench_state().receiver_set, 1, "model: where the receiver just programmed goes to");
    bench_wait(BENCH_RECEIVER_US);
    check_near(bench_state().receiver_hz, 13237500, 1, "model: oscillator of the receiver");
    check_near(bench_state().if_hz, 112500, 1, "model: IF of the receiver");
    check_value(bench_state().receiver_tuned, 1, "model: the receiver is tuned");
    check_value(bench_convert(ADC_PEAK), 30, "model: 3 kHz deviation");
    bench_write(REG_RANGE_E3E, 0x11); /* the power meter, with the pad out; peak detectors switched off */
    bench_write(REG_RANGE_E3D, 0x82);
    bench_wait(65000);
    check_near(bench_convert(ADC_RMS_INPUT), 165, 2, "model: 20 mW, tuned");

    bench_tune(2600, 500, 0x08); /* an IF of 250 kHz */
    bench_wait(BENCH_RECEIVER_US);
    check_value(bench_state().receiver_tuned, 0, "model: the receiver is tuned beside the signal");
    check_value(bench_convert(ADC_RMS_INPUT), 0, "model: power, not tuned");
    bench_write(REG_RANGE_E3D, 0x80);
    bench_write(REG_RANGE_E3E, 0x10);
    for (int i = 0; i < 100; i++) {
        uint16_t period = bench_period(0);

        bench_wait(10000);
        changes += bench_period(0) != period;
        if (i >= 10)
            check_near(bench_convert(ADC_PEAK), 165, 17, "model: noise, peaks up to 18 kHz");
    }
    check_value(changes > 80, 1, "model: the AF counter gets another reading of the noise every time");

    /* 20 dB less reach the receiver with the pad in: enough of 20 mW, not of 1 mW. */
    bench_tune(2590, 500, 0x00);
    bench_wait(BENCH_RECEIVER_US);
    check_value(bench_state().receiver_tuned, 1, "model: 20 mW behind the pad");
    machine_set_rf_input(&bench, 145500000, 1.0, false);
    check_value(bench_state().receiver_tuned, 0, "model: 1 mW behind the pad");
}

/* What the instrument does after the receiver was tuned to another frequency: first nothing, for 0.6 s per MHz of its
 * oscillator, then for some tenths of a second a power that comes and goes, and bursts from the demodulator. */
static void test_model_receiver_moves(void)
{
    static const struct {
        unsigned from, to;    /* times 1.25 kHz above 10 MHz */
        uint32_t hz;
        double away, measured; /* ms: without power at least; until the demodulator was right on the instrument */
        const char *name;
    } cases[] = {
        {2590, 2828, 433000000u, 170.0, 680.0, "13.24 to 13.54 MHz"},
        {1208, 3028, 82600000u, 1200.0, 1920.0, "11.51 to 13.79 MHz"}, /* some harmonics pass on the way */
        {3028, 1208, 68950000u, 1200.0, 1550.0, "13.79 to 11.51 MHz"},
    };

    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        double away = 0.0, still = 0.0, at = 0.0;
        unsigned changes = 0;
        uint8_t full, before = 0;
        uint64_t start;
        char what[128];

        bench_power_on(1);
        machine_set_noise(&bench, 0.0);
        bench_write(REG_ATTEN, 0x18);
        bench_write(REG_AF_FILTER, 0x82);
        bench_write(REG_RANGE_E3D, 0x82); /* the power meter */
        bench_write(REG_RANGE_E3E, 0x11);
        machine_set_rf_input(&bench, cases[c].hz, 20.0, false);
        machine_set_rf_modulation(&bench, 3.0, 1000.0);
        bench_tune(cases[c].to, 500, 0x08);
        bench_wait(BENCH_RECEIVER_US);
        full = bench_convert(ADC_RMS_INPUT);
        bench_tune(cases[c].from, 500, 0x08);
        bench_wait(BENCH_RECEIVER_US);
        bench_tune(cases[c].to, 500, 0x08);
        start = bench.cpu.cycles;
        while (at < 3000.0) {
            double last = at;
            uint8_t power, there;

            bench_wait(700);
            power = bench_convert(ADC_RMS_INPUT);
            at = (double)(bench.cpu.cycles - start) / ticks(1000);
            there = power > full / 2u;
            if (!there)
                away += at - last;
            changes += there != before;
            before = there;
            if (abs(power - full) > 1)
                still = at;
        }
        snprintf(what, sizeof what, "model: receiver from %s: no power for %.0f ms, %u changes, still after %.0f ms",
                 cases[c].name, away, changes, still);
        check_value(full > 100u && away > cases[c].away && changes >= 3u && fabs(still / cases[c].measured - 1.0) < 0.25,
                    1, what);

        bench_write(REG_RANGE_E3D, 0x80); /* the same way once more for the peak detectors, 0.1 kHz per step */
        bench_write(REG_RANGE_E3E, 0x10);
        bench_tune(cases[c].from, 500, 0x08);
        bench_wait(BENCH_RECEIVER_US * 2);
        bench_tune(cases[c].to, 500, 0x08);
        bench_wait(1000.0 * still);
        snprintf(what, sizeof what, "model: receiver from %s: peaks of the bursts", cases[c].name);
        check_value(bench_convert(ADC_PEAK) > 50u, 1, what);
        bench_wait(BENCH_RECEIVER_US * 2);
        snprintf(what, sizeof what, "model: receiver from %s: 3 kHz deviation in the end", cases[c].name);
        check_value(bench_convert(ADC_PEAK), 30, what);
    }
}

/* The peak detectors rise within milliseconds and fall within seconds. Bit 0 of E03E switches them off,
 * so that they keep their value while the voltmeter line carries something else. */
static void test_model_peak_detectors(void)
{
    bench_power_on(1);
    bench_write(REG_ATTEN, 0x18);
    bench_write(REG_AF_FILTER, 0x82);
    bench_write(REG_RANGE_E3D, 0x80);
    bench_write(REG_RANGE_E3E, 0x10);
    bench_tune(2590, 500, 0x08);
    machine_set_noise(&bench, 0.0);
    bench_wait(BENCH_RECEIVER_US);
    machine_set_rf_input(&bench, 145500000, 20.0, false);
    machine_set_rf_modulation(&bench, 10.0, 1000.0);
    bench_write(REG_RANGE_E3D, 0x81);
    bench_wait(65000);
    check_value(bench_convert(ADC_PEAK), 10, "model: the 1 % of 10 kHz that the notch leaves, ten times amplified");
    bench_write(REG_RANGE_E3D, 0x80);
    bench_wait(65000);
    check_value(bench_convert(ADC_PEAK), 100, "model: 10 kHz deviation, 65 ms later");
    machine_set_rf_modulation(&bench, 5.0, 1000.0);
    bench_wait(65000);
    check_near(bench_convert(ADC_PEAK), 93, 2, "model: 5 kHz deviation, 65 ms after 10 kHz");
    bench_wait(1000000);
    check_value(bench_convert(ADC_PEAK), 50, "model: 5 kHz deviation, a second after 10 kHz");

    bench_write(REG_RANGE_E3E, 0x11);
    bench_write(REG_RANGE_E3D, 0x82); /* 165 ADC steps of power */
    bench_wait(65000);
    bench_write(REG_RANGE_E3D, 0x80);
    bench_write(REG_RANGE_E3E, 0x10);
    check_near(bench_convert(ADC_PEAK), 46, 2, "model: peak detectors switched off during the power reading");
    bench_write(REG_RANGE_E3D, 0x82);
    bench_wait(65000);
    bench_write(REG_RANGE_E3D, 0x80);
    check_near(bench_convert(ADC_PEAK), 165, 2, "model: peak detectors left on during the power reading");

    machine_set_rf_modulation(&bench, 100.0, 1000.0);
    bench_wait(65000);
    check_value(bench_convert(ADC_PEAK), 255, "model: 100 kHz deviation, far beyond the range");
    machine_set_rf_modulation(&bench, 0.0, 1000.0);
    bench_wait(890000);
    check_near(bench_convert(ADC_PEAK), 99, 2, "model: 0.89 s after 100 kHz deviation");
}

/* Bit 3 of E017 low joins the generator and the measuring side, as the self test needs it. */
static void test_model_loop(void)
{
    bench_power_on(1);
    bench_write(REG_SYNTH_BAND, 0x40);
    bench_prepare_dividers();
    bench_load_dividers(600000000, LONG_PULSE_US, ENABLE_US);
    bench_write(REG_LEVEL_DAC_HIGH, 229); /* 0 dBm at the BNC socket */
    bench_write(REG_LEVEL_DAC_LOW, 0x04);
    bench_write(REG_ROUTING, 0x0A);
    bench_write(REG_MOD_LEVEL, 50);       /* 5 kHz of FM */
    bench_write(REG_AF_LEVEL, 0);
    bench_write(REG_ATTEN, 0x18);
    check_near(bench_state().generator_dbm, 0.0, 0.1, "model: generator level");
    check_value((long)bench_state().signal_hz, 0, "model: the generator on two sockets");
    bench_write(REG_ATTEN, 0x00);
    check_value((long)bench_state().signal_hz, 300000000, "model: the generator on one socket");
    check_near(bench_state().signal_mw, 1.25, 0.05, "model: its power there");
    check_near(bench_state().generator_fm_khz, 5.0, 0.01, "model: its deviation");
    bench_write(REG_LEVEL_DAC_LOW, 0x07);
    check_near(bench_state().generator_fm_khz, 0.0, 0.01, "model: modulation off");
}

static void test_model_af_generator(void)
{
    bench_power_on(1);
    bench_write(REG_ATTEN, 0x1B); /* 0.1 Hz per count */
    bench_write(REG_AF_COUNT_LOW, 10000 & 0xFF);
    bench_write(REG_AF_COUNT_HIGH, 10000 >> 8);
    check_value(bench_state().af_generator_locked, 0, "model: AF generator before its PLL is programmed");
    for (unsigned latch = 0; latch < PLL_LATCHES; latch++) { /* 10 MHz * 2048 / 3125 = 6.5536 MHz */
        bench_write(REG_AF_COUNT_LOW, bench_pll_word(latch, 2048, 3125));
        bench_write(REG_ATTEN, 0x1F);
        bench_write(REG_ATTEN, 0x1B);
    }
    check_value(bench_state().af_generator_locked, 1, "model: AF generator after the seven words");
    bench_write(REG_AF_COUNT_LOW, 10000 & 0xFF);
    check_near(bench_state().af_generator_hz, 1000.0, 0.01, "model: 10000 counts of 0.1 Hz");
    bench_write(REG_ATTEN, 0x1A);
    check_near(bench_state().af_generator_hz, 10000.0, 0.1, "model: 10000 counts of 1 Hz");
}

/* After every edge the count runs through 1, 2, 3; without edges it stands at 2. So a single 2 does
 * not mean that there is no signal. */
static void test_model_af_counter(void)
{
    int ones = 0, twos = 0, threes = 0;

    bench_power_on(1);
    bench_write(REG_RANGE_E3D, 0x40); /* AF INPUT */
    bench_wait(200000);
    check_value(bench_period(1), 2, "model: AF counter without a signal");
    machine_set_af_input(&bench, 1.0, 100.0, 40.0);
    bench_wait(25000);
    check_value(bench_read(REG_STATUS) & 0x18, 0x00, "model: AF counter clock at 100 Hz");
    check_value(bench_period(0), 5000, "model: AF counter at 100 Hz, 2 us per count");
    for (int i = 0; i < 5000; i++) { /* one period, looked at once per count */
        uint16_t count = bench_period(1);

        ones += count == 1;
        twos += count == 2;
        threes += count == 3;
        bench_wait(2);
    }
    check_value(ones, 1, "model: AF counter at 1 after an edge");
    check_value(twos, 1, "model: AF counter at 2 after an edge");
    check_value(threes, 1, "model: AF counter at 3 after an edge");

    machine_set_af_input(&bench, 1.0, 850.0, 40.0); /* single periods up to about 900 Hz, as on the instrument */
    bench_wait(25000);
    check_value(bench_read(REG_STATUS) & 0x18, 0x08, "model: AF counter clock at 850 Hz");
    check_value(bench_period(0), 5882, "model: AF counter at 850 Hz, 0.2 us per count");
    machine_set_af_input(&bench, 1.0, 1000.0, 40.0);
    bench_wait(25000);
    check_value(bench_read(REG_STATUS) & 0x18, 0x18, "model: AF counter clock at 1 kHz");
    check_value(bench_period(0), 50000, "model: AF counter at 1 kHz, ten periods");
    machine_set_af_input(&bench, 1.0, 5000.0, 40.0);
    bench_wait(25000);
    check_value(bench_read(REG_STATUS) & 0x18, 0x18, "model: AF counter clock at 5 kHz");
    check_value(bench_period(0), 10000, "model: AF counter at 5 kHz, ten periods");
    bench_write(REG_RANGE_E3D, 0xC0);
    bench_wait(200000);
    check_value(bench_period(1), 2, "model: AF counter connected to nothing");
    bench_write(REG_RANGE_E3E, 0xA0);
    bench_write(REG_RANGE_E3D, 0x80); /* AF INPUT through the filters */
    bench_wait(25000);
    check_value(bench_period(0), 10000, "model: AF counter behind the filters");
    machine_set_af_input(&bench, 0.0, 0.0, 40.0);
    bench_wait(200000);
    check_value(bench_period(1), 2, "model: AF counter after the end of the signal");
}

/* Writes one bit pattern to the columns and tells which rows are low. */
static uint8_t bench_rows(uint8_t columns)
{
    bench_write(REG_KEY_COLS, columns);
    return (uint8_t)~bench_read(REG_KEY_ROWS);
}

static void bench_clear_key_latch(void)
{
    bench_write(REG_STATUS, 0x00);
    bench_write(REG_STATUS, 0x20);
}

static void test_model_keys(void)
{
    bench_power_on(1);
    bench_write(REG_KEY_COLS, 0x00);
    bench_clear_key_latch();
    machine_press_key(&bench, 3, 2, ticks(80000));
    bench_wait(800);
    machine_tick(&bench);
    check_value(bench.key_irq, 0, "model: the latch waits for the capacitor in front of it");
    bench_wait(700);
    machine_tick(&bench);
    check_value(bench.key_irq, 1, "model: a key sets the latch 1 ms later");
    check_value(bench_rows(0xFB), 1u << 3, "model: the key in its column");
    check_value(bench_rows(0xF7), 0, "model: the key in another column");
    bench_write(REG_KEY_COLS, 0x00);
    bench_clear_key_latch();
    bench_wait(40000);
    machine_tick(&bench);
    check_value(bench.key_irq, 0, "model: a held key does not set the latch again");
    bench_rows(0xFF);
    bench_rows(0x00);
    bench_wait(5000);
    machine_tick(&bench);
    check_value(bench.key_irq, 0, "model: nor does a scan, which is too short for the capacitor");
    bench_write(REG_KEY_COLS, 0xFF);
    bench_wait(3000);
    bench_write(REG_KEY_COLS, 0x00);
    bench_wait(2000);
    machine_tick(&bench);
    check_value(bench.key_irq, 1, "model: but a key line open for 3 ms does");

    /* Another key before the first is released */
    bench_clear_key_latch();
    machine_press_key(&bench, 5, 6, ticks(80000));
    check_value(bench_rows(0x00), 1u << 3 | 1u << 5, "model: two keys held");
    bench_wait(45000);
    check_value(bench_rows(0x00), 1u << 5, "model: the first one released");
    bench_wait(45000);
    check_value(bench_rows(0x00), 0, "model: both released");

    /* Contacts that bounce for 10 ms, looked at every 0.1 ms */
    int changes[4] = {0}; /* while pressed, while held, while released, afterwards */
    uint8_t before = 0;
    machine_set_key_bounce(&bench, 10.0);
    machine_press_key(&bench, 3, 2, ticks(80000));
    for (int i = 0; i < 1200; i++) {
        uint8_t rows = bench_rows(0x00);

        changes[i <= 100 ? 0 : (i < 800 ? 1 : (i <= 900 ? 2 : 3))] += rows != before;
        before = rows;
        bench_wait(100);
    }
    if (changes[0] < 3 || changes[2] < 3) {
        printf("FAIL: model: %d and %d changes of a bouncing contact\n", changes[0], changes[2]);
        failures++;
    }
    check_value(changes[1], 0, "model: changes while the key is held");
    check_value(changes[3], 0, "model: changes after the key is released");
}

static machine before_realtime;

/*
 * Switches the instrument on with the real-time model: ideal analog parts, nothing connected. The
 * main loop then runs with run_us, keys are pressed with machine_press_key, and machine_get_state
 * tells what the hardware makes of the registers. The clock runs on, as the firmware keeps times.
 */
static void realtime_machine(uint32_t seed)
{
    uint64_t now = m.cpu.cycles;

    if (!m.rt.on)
        before_realtime = m;
    machine_init(&m);
    m.cpu.cycles = now;
    machine_ideal_eeprom(&m);
    machine_set_realtime(&m, true, seed);
    wait_for_bus();
}

static void power_on_realtime(uint32_t seed)
{
    realtime_machine(seed);
    app_power_on();
}

/* Back to the hardware as it was before, which finishes at once, and the instrument switched on again. */
static void end_realtime(void)
{
    uint64_t now = m.cpu.cycles;

    m = before_realtime;
    m.cpu.cycles = now;
    app_power_on();
    poll_all();
}

/* How time passes in this program with the model on: as on the board. */
static void test_realtime_clock(void)
{
    power_on_realtime(1);

    uint32_t start = hal_micros();
    for (int i = 0; i < 100; i++)
        hal_read(REG_KEY_ROWS);
    check_near(hal_micros() - start, 360, 2, "100 reads, in microseconds");
    start = hal_micros();
    for (int i = 0; i < 3; i++)
        hal_write(REG_KEY_COLS, 0);
    check_near(hal_micros() - start, 1, 1, "three writes wait in the queue");
    hal_read(REG_KEY_ROWS);
    check_near(hal_micros() - start, 14, 2, "a read waits for them");
    for (int i = 0; i < 100; i++)
        hal_write(REG_KEY_COLS, 0);
    uint64_t written = m.cpu.cycles;
    hal_delay_us(500);
    check_near((double)(m.cpu.cycles - written), (double)ticks(500), 1, "a delay starts after the last write");
    start = hal_micros();
    hal_delay_ms(20);
    check_near(hal_micros() - start, 20000, 2, "a delay of 20 ms");
    start = hal_millis();
    run_us(100000);
    check_near(hal_millis() - start, 100, 5, "the main loop runs for 100 ms");
    end_realtime();
}

/* The firmware at the speed of the board: a reading appears and a key is taken. */
static void test_realtime_firmware(void)
{
    power_on_realtime(1);
    machine_set_af_input(&m, 0.5, 1000.0, 20.0);
    run_us(2000000);
    check_row(11, "0.500V", "AF voltmeter at the board's speed");
    machine_press_key(&m, 0, 0, ticks(80000));
    run_us(500000);
    check_row(0, "TRANSMITTER TEST", "TX key at the board's speed");
    end_realtime();
}

/* The input relays still move after the switch to the transmitter test, to DUPLEX and to the
 * other socket: the RF counter's gate opens only 20 ms after them, and the main loop goes on. */
static void test_rf_gate_after_relays(void)
{
    power_on_realtime(1);
    run_us(1000000);
    relay_written_us = -1;
    gates_after_relays = gate_running = gate_spoiled = spoiled_counts_read = 0;
    watch_gate_after_relays = 1;
    machine_press_key(&m, 0, 0, ticks(80000)); /* TX */
    run_us(600000);
    check_row(0, "TRANSMITTER TEST", "TX test for the gate after the relays");
    machine_press_key(&m, 1, 6, ticks(80000)); /* SELECT: the other socket */
    run_us(600000);
    machine_press_key(&m, 7, 0, ticks(80000)); /* DUPLEX */
    run_us(600000);
    watch_gate_after_relays = 0;
    check_value(gates_after_relays >= 3, 1, "the RF counter starts after each switch");
    check_value(spoiled_counts_read, 0, "no count read whose gate was open while a relay changed");
    check_value(gate_after_relays_min_us >= 20000, 1, "the RF counter's gate opens 20 ms after the relays");
    if (gate_after_relays_min_us < 20000)
        printf("  shortest: %lld us after a relay write\n", (long long)gate_after_relays_min_us);
    end_realtime();
}

/* ---- waiting for the hardware --------------------------------------------------------------- */

static void rt_key(uint8_t code)
{
    app_key(code);
    run_us(1000);
}

static machine_state rt_state(void)
{
    machine_state state;

    machine_get_state(&m, &state);
    return state;
}

/* The number in a reading, in its base unit: "20.0mW" gives 0.02. */
static double reading_value(uint8_t reading)
{
    const char *text = readings_get(reading);
    char *unit;
    double value = strtod(text, &unit);

    if (unit == text)
        return -1.0;
    if (unit[0] == 'u')
        return value * 1e-6;
    if (unit[0] == 'm')
        return value * 1e-3;
    if (unit[0] == 'k')
        return value * 1e3;
    return unit[0] == 'M' ? value * 1e6 : value;
}

static void check_conversions(const char *what)
{
    realtime_counts counts = rt_state().counts;

    check_value(counts.read_unfinished, 0, what);
    check_value(counts.aborted + 10 * counts.switched, 0, what);
}

/* Each reading belongs to its own conversion, so SINAD, S/N, power and deviation are right. */
static void test_adc_waits(void)
{
    static const double sinad[] = {6.0, 12.0, 20.0, 30.0, 40.0};

    power_on_realtime(1);
    run_us(200000);
    machine_clear_counts(&m);
    for (size_t i = 0; i < sizeof sinad / sizeof sinad[0]; i++) {
        machine_set_af_receiver(&m, 0.5, sinad[i]);
        run_us(6000000);
        check_near(reading_value(READING_RX_SECOND), sinad[i], 0.11, "SINAD at the board's speed");
    }
    check_conversions("receiver test: conversions cut short");
    end_realtime();

    /* S/N: the noise is read 200 ms after the modulation went off. */
    power_on_realtime(2);
    machine_set_af_receiver(&m, 0.5, 30.0);
    rt_key(KEY_SINAD_SN);
    rt_key(KEY_SINAD_SN);
    run_us(8000000);
    check_value(meter_mode(), MEASURE_SN, "S/N selected");
    check_near(reading_value(READING_RX_SECOND), 30.0, 0.15, "S/N at the board's speed");
    end_realtime();
}

static void check_transmitter(double mw, int pad_in, const char *what)
{
    run_us(6000000);
    check_near(reading_value(READING_POWER) * 1000.0 / mw, 1.0, 0.02, what);
    check_near(tx_measured_hz(), 145.5e6, 20.0, what);
    check_near(reading_value(READING_MOD_LEVEL), 3000.0, 100.0, what);
    check_value(rt_state().receiver_tuned, 1, what);
    check_value(rt_state().pad_in, pad_in, what);
}

/* The power range follows the power, not the deviation, and with it the 20 dB pad. */
static void test_transmitter_waits(void)
{
    for (int manual = 0; manual < 2; manual++) {
        power_on_realtime((uint32_t)(3 + manual));
        machine_set_noise(&m, 24.0);
        rt_key(KEY_TX);
        run_us(1000000);
        machine_clear_counts(&m);
        if (manual) {
            static const uint8_t keys[] = {KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_POINT, KEY_5, KEY_MHZ};
            for (size_t i = 0; i < sizeof keys; i++)
                rt_key(keys[i]);
        }
        machine_set_rf_modulation(&m, 3.0, 1000.0);
        machine_set_rf_input(&m, 145500000u, 5.0, false);
        check_transmitter(5.0, 0, "transmitter test: 5 mW");
        machine_set_rf_input(&m, 145500000u, 5000.0, false);
        check_transmitter(5000.0, 1, "transmitter test: 5 W");
        machine_set_rf_input(&m, 145500000u, 50000.0, false);
        check_transmitter(50000.0, 1, "transmitter test: 50 W");
        machine_set_rf_input(&m, 145500000u, 20.0, false);
        check_transmitter(20.0, 0, "transmitter test: 20 mW after 50 W");
        check_conversions("transmitter test: conversions cut short");
        end_realtime();
    }
}

/* DUPLEX: the transmitter's deviation does not come through the receiver's notch path. */
static void test_duplex_deviation(void)
{
    power_on_realtime(5);
    machine_set_af_receiver(&m, 0.5, 20.0);
    machine_set_rf_modulation(&m, 3.0, 1000.0);
    machine_set_rf_input(&m, 145500000u, 1000.0, false);
    rt_key(KEY_DUPLEX);
    run_us(10000000);
    check_near(reading_value(READING_MOD_LEVEL), 3000.0, 50.0, "DUPLEX: deviation, two sockets");
    check_near(reading_value(READING_RX_SECOND), 20.0, 0.2, "DUPLEX: SINAD");
    rt_key(KEY_SELECT);
    run_us(10000000);
    check_near(reading_value(READING_MOD_LEVEL), 3000.0, 50.0, "DUPLEX: deviation, one socket");
    check_value(rt_state().counts.read_unfinished, 0, "DUPLEX: conversions read too early");
    end_realtime();
}

/* A conversion takes up to 0.3 ms. The rest is a reserve, for an instrument whose converter is slower. */
static void test_adc_reserve(void)
{
    double us;
    uint64_t start;

    power_on_realtime(1);
    adc_start(ADC_RMS);
    wait_for_bus();
    start = m.cpu.cycles;
    while (!adc_done())
        pass_time(ticks(4));
    us = (double)(m.cpu.cycles - start) * 1.0e6 / MACHINE_CPU_HZ;
    check_value(us > 450.0 && us < 520.0, 1, "ADC: read about 0.5 ms after the start");
    end_realtime();
}

static void start_selftest(void)
{
    rt_key(KEY_HELP);
    rt_key(KEY_SCOPE);
    check_value(selftest_active(), 1, "self test started");
}

/* RF counter: never started while it runs, not even when no drawing takes time; and it gets going
 * from whatever state its gate is in. */
static void test_rf_counter_waits(void)
{
    power_on_realtime(6);
    machine_set_rf_input(&m, 145500000u, 20.0, false);
    rt_key(KEY_TX);
    run_us(3000000);
    rt_key(KEY_HOLD_DISPLAY);
    run_us(5000000);
    check_value(rt_state().counts.gate_restarts, 0, "transmitter test with HOLD: starts of the running counter");
    check_near(tx_measured_hz(), 145.5e6, 20.0, "transmitter test with HOLD: counts");
    rt_key(KEY_HOLD_DISPLAY);
    rt_key(KEY_DUPLEX);
    run_us(3000000);
    rt_key(KEY_HOLD_DISPLAY);
    run_us(5000000);
    check_value(rt_state().counts.gate_restarts, 0, "DUPLEX with HOLD: starts of the running counter");
    rt_key(KEY_HOLD_DISPLAY);

    end_realtime();

    power_on_realtime(6);
    start_selftest();
    check_value(rt_state().pad_in, 0, "self test: the 20 dB pad is out at once");
    run_us(25000000); /* into test 3.0 */
    check_value(rt_state().counts.gate_restarts, 0, "self test: starts of the running counter");
    int elsewhere = 0;
    for (int i = 0; i < 2000; i++) {
        run_us(1000);
        elsewhere += (m.io[REG_RANGE_E3E - IO_BASE] & 0x30u) != 0x10u;
    }
    check_value(elsewhere, 0, "self test: measures nothing but the transmitter side");
    end_realtime();

    power_on_realtime(8);
    machine_set_rf_input(&m, 145500000u, 20.0, false);
    run_us(300000);
    machine_set_gate(&m, GATE_STOPPED_OPEN);
    rt_key(KEY_DUPLEX);
    run_us(3000000);
    check_near(tx_measured_hz(), 145.5e6, 20.0, "DUPLEX: the RF counter counts after its gate stood open");
    end_realtime();

    for (int state = GATE_STOPPED_OPEN; state <= GATE_STOPPED_CLOSED; state++) {
        for (uint32_t seed = 1; seed <= 3; seed++) {
            power_on_realtime(seed);
            machine_set_rf_input(&m, 145500000u, 20.0, false);
            run_us(300000);
            machine_set_gate(&m, (gate_state)state);
            rt_key(KEY_TX);
            run_us(1000000);
            check_near(tx_measured_hz(), 145.5e6, 20.0, "the RF counter counts from any state of its gate");
            end_realtime();
        }
    }
}

/* The results over the remote interface: while the test runs, at its end, and after it is closed. */
static void test_selftest_results(void)
{
    char text[SELFTEST_TEXT_SIZE];
    int passed = 0;

    power_on_realtime(5);
    run_us(300000);
    start_selftest();
    run_us(5000000);
    check_value(selftest_result_text(0, text), 1, "self test results: first test");
    check_value(!strncmp(text, "1.0 PASSED ", 11) && strstr(text, "Hz") != NULL, 1, "self test results: 1.0");
    selftest_result_text(1, text);
    check_text(text, "1.1 ACTIVE", "self test results: the test that runs");
    selftest_result_text(12, text);
    check_text(text, "3.3 -", "self test results: a test still to come");
    run_us(45000000);
    for (int i = 0; i < 4 && (selftest_active() || help_active()); i++)
        rt_key(KEY_HOLD_DISPLAY);
    for (uint8_t i = 0; selftest_result_text(i, text); i++)
        passed += strstr(text, " PASSED ") != NULL;
    check_value(passed, 13, "self test results after it is closed");
    check_value(selftest_result_text(13, text), 0, "self test results: there are 13");
    end_realtime();
}

/* Which frequency FREQ means in the transmitter test. */
static void test_tx_freq_group(void)
{
    static const struct {
        uint8_t before[5];
        const char *what;
    } ways[] = {
        {{KEY_SELECT, KEY_SELECT}, "TX FREQ: FREQ alone"},
        {{KEY_RF_GEN}, "TX FREQ: RF GEN before"},
        {{KEY_AF_GEN, KEY_RF_GEN}, "TX FREQ: AF GEN, RF GEN"},
        {{KEY_AF_GEN, KEY_TX}, "TX FREQ: AF GEN, TX"},
        {{KEY_AF_GEN}, "TX FREQ: AF GEN, but a value in MHz"},
        {{KEY_AF_GEN, KEY_FREQ, KEY_2, KEY_KHZ}, "TX FREQ: AF frequency typed before"},
    };

    for (size_t i = 0; i < sizeof ways / sizeof ways[0]; i++) {
        app_init();
        PRESS(KEY_TX);
        for (size_t k = 0; k < sizeof ways[i].before && ways[i].before[k]; k++)
            PRESS(ways[i].before[k]);
        PRESS(KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_POINT, KEY_5, KEY_MHZ);
        check_value(app_tx_manual(), 1, ways[i].what);
        check_value(screen_has("145.5MHz"), 1, ways[i].what);
    }
    /* RF GEN or FREQ is enough to select the field: label in reverse field, cursor below the first digit. */
    static const uint8_t direct[] = {KEY_RF_GEN, KEY_FREQ};

    for (size_t i = 0; i < sizeof direct; i++) {
        power_on_realtime(2);
        machine_set_rf_input(&m, 145500000u, 20.0, false);
        rt_key(KEY_TX);
        run_us(4000000);
        check_value(m.screen[2][1], 'T', "TX FREQ: not selected at first");
        check_value(m.screen[2][25], '2', "TX FREQ: the band is shown");
        rt_key(direct[i]);
        run_us(3000000); /* the count goes on and is shown, the cursor stays */
        check_value(m.screen[2][1], 'T' + 32, "TX FREQ: selected at once");
        check_value(m.screen[3][11], SCREEN_CURSOR, "TX FREQ: cursor at once");
        rt_key(KEY_4);
        rt_key(KEY_3);
        run_us(3000000);
        check_value(m.screen[3][13], SCREEN_CURSOR, "TX FREQ: the cursor follows the digits and stays");
        rt_key(KEY_3);
        rt_key(KEY_MHZ);
        run_us(500000);
        check_text(screen_has("433MHz") ? "433MHz" : "", "433MHz", "TX FREQ: typed right after the key");
        check_value(m.screen[2][1], 'T', "TX FREQ: no longer selected after the entry");
        rt_key(KEY_AF_GEN);
        rt_key(KEY_FREQ);
        run_us(100000);
        check_value(m.screen[2][1], 'T', "TX FREQ: FREQ after AF GEN does not select it");
        end_realtime();
    }
    app_init();
    PRESS(KEY_TX, KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_POINT, KEY_5, KEY_MHZ);
    PRESS(KEY_AF_GEN, KEY_FREQ, KEY_3, KEY_KHZ);
    check_near(strtod(readings_get(READING_AF_GEN_FREQ), NULL), 3.0, 0.001, "AF GEN, FREQ is still the AF generator");
    check_value(screen_has("145.5MHz"), 1, "and leaves the transmitter's frequency alone");
}

/* RX=TX FREQ fetches the frequency from the other test. */
static double gen_mhz(void) { return strtod(readings_get(READING_GEN_FREQ), NULL); }

/* In DUPLEX the key gives the generator the measured transmitter frequency, if it can have it;
 * otherwise the generator stays where it is, and so does its frequency on the screen. */
static void test_rx_equals_tx_duplex(void)
{
    bool rf_model = m.rf_model;

    app_init();
    poll_all();
    PRESS(KEY_DUPLEX, KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_MHZ);
    m.rf_model = false;
    machine_set_rf(&m, 300u, true); /* nothing but noise at the counter */
    for (int i = 0; i < 3000; i++)
        poll_all();
    CAPTURE_SYNTH(PRESS(KEY_RX_EQUALS_TX); poll_all());
    check_value(synth_writes_len, 0, "DUPLEX, RX=TX with 300 Hz measured: the generator stays");
    check_text(readings_get(READING_GEN_FREQ), "145.00000MHz", "DUPLEX, RX=TX with 300 Hz measured: GEN FREQ stays");

    machine_set_rf(&m, 433000000u, true);
    for (int i = 0; i < 3000; i++)
        poll_all();
    CAPTURE_SYNTH(PRESS(KEY_RX_EQUALS_TX); poll_all());
    check_generator(43300000, "DUPLEX, RX=TX with 433 MHz measured");
    check_text(readings_get(READING_GEN_FREQ), "433.00000MHz", "DUPLEX, RX=TX with 433 MHz measured: GEN FREQ");
    machine_set_rf(&m, 0u, false);
    m.rf_model = rf_model;
    app_init();
    poll_all();
}

static void test_rx_equals_tx(void)
{
    static const uint8_t mhz433[] = {KEY_RF_GEN, KEY_FREQ, KEY_4, KEY_3, KEY_3, KEY_MHZ};

    power_on_realtime(4);
    rt_key(KEY_RX_EQUALS_TX);
    check_near(gen_mhz(), 300.0, 0.0001, "RX=TX FREQ in RX: no transmitter yet, nothing changes");
    for (size_t i = 0; i < sizeof mhz433; i++)
        rt_key(mhz433[i]);
    rt_key(KEY_TX);
    machine_set_rf_input(&m, 145500000u, 20.0, false);
    run_us(6000000);
    rt_key(KEY_RX);
    rt_key(KEY_RX_EQUALS_TX);
    run_us(300000);
    check_near(gen_mhz(), 145.5, 0.0001, "RX=TX FREQ in RX: the frequency measured last");
    check_near(rt_state().generator_hz, 145.5e6, 10.0, "RX=TX FREQ in RX: the generator follows");

    for (size_t i = 0; i < sizeof mhz433; i++)
        rt_key(mhz433[i]);
    rt_key(KEY_TX);
    run_us(5000000);
    rt_key(KEY_FREQ); /* an entry that has been started is dropped */
    rt_key(KEY_5);
    rt_key(KEY_RX_EQUALS_TX);
    run_us(100000);
    check_value(app_tx_manual() && screen_has("433.00000MHz"), 1, "RX=TX FREQ in TX: the generator's frequency");
    check_value(m.screen[2][1], 'T', "RX=TX FREQ in TX: the entry is over");

    rt_key(KEY_FREQ);
    rt_key(KEY_2);
    rt_key(KEY_8);
    rt_key(KEY_MHZ);
    rt_key(KEY_RX);
    rt_key(KEY_RX_EQUALS_TX);
    run_us(300000);
    check_near(gen_mhz(), 28.0, 0.0001, "RX=TX FREQ in RX: the typed transmitter frequency");
    end_realtime();
}

/* ---- one choice of the RF socket for both tests --------------------------------------------- */

#define GENERATOR_AT_BNC 0x10u /* REG_ATTEN; the measuring side has the other socket */

static void check_socket(int bnc, const char *what)
{
    poll_all();
    check_value(app_input_select(), !bnc, what);
    check_value(m.leds & (0x10u | 0x08u), bnc ? 0x08 : 0x10, what);
    if (app_is_transmit())
        check_value((m.io[REG_ATTEN - IO_BASE] & GENERATOR_AT_BNC) != 0, !bnc, what);
    else if (!screen_has("AUDIO TEST"))
        check_value((m.io[REG_ATTEN - IO_BASE] & GENERATOR_AT_BNC) != 0, bnc, what);
}

static void run_selftest(void)
{
    PRESS(KEY_HELP, KEY_SCOPE);
    check_value(selftest_active(), 1, "self test started");
    for (int i = 0; i < 110000; i++) /* into the modulation tests, the last ones measure PM */
        poll_all();
    for (int i = 0; i < 4 && (selftest_active() || help_active()); i++)
        PRESS(KEY_HOLD_DISPLAY);
    check_value(selftest_active() || help_active(), 0, "self test and HELP closed");
}

static void walk_through_tests(int bnc)
{
    check_socket(bnc, "socket: where it was selected");
    PRESS(KEY_TX);
    check_socket(bnc, "socket: transmitter test");
    PRESS(KEY_RX);
    check_socket(bnc, "socket: receiver test");
    PRESS(KEY_AF_GEN);
    check_socket(bnc, "socket: AUDIO TEST");
    run_selftest();
    check_socket(bnc, "socket: AUDIO TEST after the self test");
    PRESS(KEY_TX);
    check_socket(bnc, "socket: transmitter test after AUDIO TEST");
    PRESS(KEY_DUPLEX, KEY_TX);
    check_socket(bnc, "socket: transmitter test after DUPLEX");
    PRESS(KEY_DUPLEX, KEY_SELECT, KEY_RX);
    check_socket(bnc, "socket: receiver test after DUPLEX with one socket");
    PRESS(KEY_TX);
    run_selftest();
    check_socket(bnc, "socket: transmitter test after the self test");
    PRESS(KEY_RX);
    run_selftest();
    check_socket(bnc, "socket: receiver test after the self test");
}

static void test_shared_socket(void)
{
    uint8_t calibration[0x17];

    app_init();
    check_socket(0, "socket: N at power-on");
    PRESS(KEY_SELECT);
    walk_through_tests(1);
    PRESS(KEY_TX, KEY_SELECT);
    walk_through_tests(0);
    PRESS(KEY_TX, KEY_SELECT);
    walk_through_tests(1);

    /* A level that the N socket cannot have moves as with SELECT in the receiver test, and no socket
     * gets more than it had or will have. */
    memcpy(calibration, &m.eeprom[0x700], sizeof calibration);
    memset(&m.eeprom[0x700], 0, sizeof calibration);
    app_init();
    PRESS(KEY_SELECT, KEY_RF_GEN, KEY_LEVEL, KEY_MINUS, KEY_5, KEY_DBM);
    worst_peak = 0;
    press_watched("TX", KEY_TX, 0);
    press_watched("SELECT", KEY_SELECT, 0);
    press_watched("RX", KEY_RX, 0);
    check_text(readings_get(READING_GEN_LEVEL), "-25.0dBm", "-5 dBm at BNC, then N selected in the transmitter test");
    PRESS(KEY_LEVEL, KEY_MINUS, KEY_1, KEY_3, KEY_5, KEY_DBM);
    press_watched("TX", KEY_TX, 0);
    press_watched("SELECT", KEY_SELECT, 0);
    press_watched("RX", KEY_RX, 0);
    check_text(readings_get(READING_GEN_LEVEL), "-115.0dBm", "-135 dBm at N, then BNC selected in the transmitter test");
    PRESS(KEY_LEVEL, KEY_MINUS, KEY_5, KEY_0, KEY_DBM);
    press_watched("TX", KEY_TX, 0);
    press_watched("SELECT", KEY_SELECT, 0);
    press_watched("DUPLEX", KEY_DUPLEX, 0);
    press_watched("RX", KEY_RX, 0);
    check_text(readings_get(READING_GEN_LEVEL), "-50.0dBm", "a level both sockets can have stays");
    check_value(worst_peak, 0, "no level peak when the socket changes between the tests");
    memcpy(&m.eeprom[0x700], calibration, sizeof calibration);

    /* STORE and RECALL: a store of either test sets the choice for both. */
    m.eeprom[0x6BB] = 0; /* storing allowed */
    app_init();
    PRESS(KEY_SELECT, KEY_TX, KEY_STORE, KEY_1, KEY_5, KEY_SELECT, KEY_RX);
    check_socket(0, "socket: N before RECALL");
    PRESS(KEY_RECALL, KEY_1, KEY_5);
    check_socket(1, "socket: transmitter test recalled with BNC");
    PRESS(KEY_RX);
    check_socket(1, "socket: receiver test after that RECALL");
    app_init();
    poll_all();
}

/* DUPLEX and the self test leave the transmitter test as it was. */
static void test_transmitter_settings_kept(void)
{
    for (int selftest = 0; selftest < 2; selftest++) {
        const char *what = selftest ? "transmitter settings after the self test" : "transmitter settings after DUPLEX";

        app_init();
        PRESS(KEY_TX, KEY_AM_PERCENT);
        tx_am_key_again(); /* USB */
        PRESS(KEY_DISTORTION);
        instrument_settings before, after;
        memset(&before, 0, sizeof before);
        tx_get_settings(&before);
        check_value(before.sideband, SIDEBAND_USB, "USB selected");
        if (selftest)
            run_selftest();
        else
            PRESS(KEY_DUPLEX, KEY_FM, KEY_TX);
        memset(&after, 0, sizeof after);
        tx_get_settings(&after);
        check_value(after.mod_kind, before.mod_kind, what);
        check_value(after.sideband, before.sideband, what);
        check_value(after.distortion, 1, what);
        check_value(after.input_select, before.input_select, what);
    }

    /* Without a typed frequency too, the receiver goes back to the transmitter. */
    power_on_realtime(7);
    machine_set_rf_modulation(&m, 3.0, 1000.0);
    machine_set_rf_input(&m, 145500000u, 20.0, false);
    rt_key(KEY_TX);
    run_us(4000000);
    check_value(rt_state().receiver_tuned, 1, "receiver tuned before the self test");
    start_selftest();
    run_us(3000000);
    rt_key(KEY_HOLD_DISPLAY);
    rt_key(KEY_HOLD_DISPLAY);
    run_us(200000);
    check_value(app_is_transmit(), 1, "transmitter test after the self test");
    check_value(rt_state().receiver_set, 1, "receiver tuned again after the self test");
    end_realtime();
}

/* ---- RF and AF generator -------------------------------------------------------------------- */

#define GENERATOR_SEEDS 10u
#define LAST_REG(a) (m.io[(a) - IO_BASE])

static uint32_t next_random(uint32_t *state, uint32_t below)
{
    *state = *state * 1103515245u + 12345u;
    return (*state >> 8) % below;
}

/* What arrives in the dividers must be exactly the frequency asked for. */
static void check_rf_hz(double hz, const char *what)
{
    machine_state state;

    run_us(2000);
    state = rt_state();
    if (!state.generator_locked || state.generator_hz != hz) {
        printf("FAIL: %s: %s at %.0f Hz instead of %.0f Hz\n", what, state.generator_locked ? "locked" : "not locked",
               state.generator_hz, hz);
        failures++;
    }
}

static void check_rf(long hundred_hz, const char *what) { check_rf_hz(hundred_hz * 100.0, what); }

/* Every frequency arrives, from the first one after power-on, with anything in the FIFOs. */
static void test_rf_generator(void)
{
    /* One inside every band, then both sides of every limit, in 100 Hz. */
    static const long list[] = {
        300000, 725001, 1000000, 1455000, 2000000, 3000000, 4339200, 6000000, 7000000, 9123456,
        4000, 599999, 600000, 879999, 880000, 1299999, 1300000, 1649999, 1650000, 2599999, 2600000,
        3999999, 4000000, 5299999, 5300000, 6299999, 6300000, 7999999, 8000000, 9999999, 10000000,
    };

    for (uint32_t seed = 1; seed <= GENERATOR_SEEDS; seed++) {
        uint32_t random = seed;

        power_on_realtime(seed);
        check_rf(3000000, "generator after power-on");
        for (size_t i = 0; i < sizeof list / sizeof list[0]; i++) {
            synth_set_frequency((int32_t)(list[i] * 10));
            check_rf(list[i], "generator, bands and their limits");
        }
        for (int i = 0; i < 50; i++) {
            long freq = 4000 + (long)next_random(&random, 9996001);

            synth_set_frequency((int32_t)(freq * 10));
            check_rf(freq, "generator, random steps");
        }
        /* One after the other without a pause, as with the knob. */
        for (long step = 0; step < 100; step++)
            synth_set_frequency((int32_t)((1455000 + step) * 10));
        check_rf(1455099, "generator, 100 steps at once");
        check_value(m.rt.counts.synth_digits_lost > 16u, 0, "generator: digits lost after power-on");
    }
    end_realtime();
}

/* Register writes past the firmware put the dividers out of step. They come right again by themselves,
 * and the 10 dB pad stays as it was written. */
static void test_rf_generator_recovers(void)
{
    power_on_realtime(3);
    m.eeprom[0x6BB] = 0; /* PO allowed */
    synth_set_frequency(14550000);
    check_rf(1455000, "generator before PO");

    machine_gpib_set_remote(&m, true);
    for (int pad_out = 0; pad_out < 2; pad_out++) {
        gpib_send_line(pad_out ? "PO57345,176" : "PO57345,48"); /* E001: the enable, and never its end */
        check_rf(1455000, "generator after PO to E001");
        check_value(LAST_REG(REG_SYNTH_DATA) >> 7, pad_out, "10 dB pad after PO to E001");
        gpib_send_line(pad_out ? "PO57345,225" : "PO57345,97"); /* E001: a digit too many */
        check_rf(1455000, "generator after a digit by PO");
        check_value(LAST_REG(REG_SYNTH_DATA) >> 7, pad_out, "10 dB pad after a digit by PO");
    }
    gpib_send_line("DU57344,0,48"); /* E000 and E001 */
    check_rf(1455000, "generator after DU to the band too");
    machine_gpib_set_remote(&m, false);
    run_us(100000);

    PRESS(KEY_HELP, KEY_BAR_CHART, KEY_HELP, KEY_2, KEY_9, KEY_5); /* the calibration data menu */
    check_value(service_active(), 1, "calibration data menu");
    PRESS(KEY_RX, KEY_5, KEY_7, KEY_3, KEY_4, KEY_5);
    PRESS(KEY_DUPLEX, KEY_4, KEY_8, KEY_DUPLEX);
    check_rf(1455000, "generator after the calibration data menu");
    PRESS(KEY_TONES);
    check_value(regmenu_active(), 1, "register menu");
    for (int i = 0; i < 40 && !screen_has("SYNTH STROBES"); i++)
        PRESS(KEY_FREQ_UP);
    check_value(screen_has("SYNTH STROBES"), 1, "register menu: page of E001");
    check_row(30, "USE FREQ UP / DOWN TO CHANGE THE PAGE", "register menu: how to change the page");
    hal_write(REG_SYNTH_DATA, 0x30); /* out of step */
    run_us(5000);
    PRESS(KEY_SELECT);
    check_rf(1455000, "generator after the register menu");
    check_value(LAST_REG(REG_SYNTH_DATA) >> 7, 1, "10 dB pad after the register menu");

    hal_write(REG_SYNTH_DATA, 0x30);
    run_us(5000);
    hal_write(REG_SYNTH_BAND, 0x8C);
    hal_write(REG_SYNTH_DATA, 0x61);
    app_init(); /* a device clear */
    check_rf(3000000, "generator after a device clear");
    end_realtime();
}

static void check_af(uint32_t tenths_hz, const char *what)
{
    machine_state state = rt_state();
    double want = tenths_hz / 10.0, step = tenths_hz < 32768u ? 0.01 : 0.51;
    uint8_t range = tenths_hz < 32768u ? 3 : (tenths_hz <= 100000u ? 2 : 0);

    check_value(state.af_generator_locked, 1, what);
    check_near(state.af_generator_hz, want, step, what);
    check_value(LAST_REG(REG_ATTEN) & 0x07, range, what); /* strobe low, and the range of the count */
}

/* The PLL gets its words at power-on, and the range bits follow the frequency. */
static void test_af_generator(void)
{
    static const uint32_t list[] = {
        200, 299, 300, 670, 999, 1000, 2999, 3000, 4000, 9999, 10000, 10001, 29999, 30000, 32767, 32768,
        32770, 40000, 99990, 100000, 100010, 163830, 163840, 163850, 199990, 200000,
    };

    for (uint32_t seed = 1; seed <= GENERATOR_SEEDS; seed++) {
        uint32_t random = seed;

        power_on_realtime(seed);
        check_af(10000, "AF generator after power-on");
        uint8_t others = LAST_REG(REG_ATTEN) & 0xF8u;
        for (size_t i = 0; i < sizeof list / sizeof list[0] + 50; i++) {
            size_t fixed = sizeof list / sizeof list[0];
            modulation_state state = {.deviation = 15000u,
                                      .freq = i < fixed ? list[i] : 200u + next_random(&random, 199801u)};

            modulation_apply(&state);
            check_af(state.freq, "AF generator frequency");
            check_value(LAST_REG(REG_ATTEN) & 0xF8u, others, "attenuator and sockets after an AF change");
        }
    }

    /* By the keys: MOD FREQ in the receiver test, then the AF generator in the transmitter test. */
    PRESS(KEY_SET_MOD, KEY_FREQ, KEY_1, KEY_2, KEY_POINT, KEY_5, KEY_KHZ);
    check_af(125000, "MOD FREQ 12.5 kHz");
    PRESS(KEY_LEVEL, KEY_3, KEY_KHZ); /* the level of the modulation */
    PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_MINUS, KEY_4, KEY_0, KEY_DBM);
    check_af(125000, "MOD FREQ after a level change");
    PRESS(KEY_TX);
    check_af(10000, "AF generator, 1 kHz");
    PRESS(KEY_AF_GEN, KEY_FREQ, KEY_4, KEY_KHZ);
    check_af(40000, "AF generator, 4 kHz");
    PRESS(KEY_RX);
    check_af(125000, "MOD FREQ after the transmitter test");

    /* A strobe left on by PO would let every count into the PLL; a device clear programs it again. */
    hal_write(REG_ATTEN, LAST_REG(REG_ATTEN) | 0x04u);
    hal_write(REG_AF_COUNT_LOW, 0x07);
    app_init();
    check_af(10000, "AF generator after a device clear");
    end_realtime();
}

static int af_out_early;
static void note_af_out(void) { af_out_early = LAST_REG(REG_AF_RANGE_DAC); }

/* The register of the AF GEN OUTPUT level holds anything at power-on: zero first, then 10 mV. */
static void test_af_output_at_power_on(void)
{
    LAST_REG(REG_AF_RANGE_DAC) = 0xFF;
    LAST_REG(REG_ROUTING) = 0x00;
    af_out_early = -1;
    delay_hook = note_af_out;
    app_power_on();
    check_value(af_out_early, 0, "AF GEN OUTPUT during power-on");
    check_value(LAST_REG(REG_AF_RANGE_DAC), 10, "AF GEN OUTPUT after power-on: 10 mV");
    check_value(LAST_REG(REG_ROUTING) & 0x70u, 0x30, "AF GEN OUTPUT after power-on: 1 mV per count, fixed source");
}

/* From here on the pads are in: see level_init, which has them out for a moment with the DAC at zero, and waits until
 * they are in again. */
static void watch_after_pads(void)
{
    socket_peak[0] = socket_peak[1] = SOCKET_OFF;
    watch_peaks = 1;
}
static void pads_go_in(void) { delay_hook = watch_after_pads; }

static void check_peaks(int allowed, const char *what)
{
    watch_peaks = 0;
    for (int bnc = 0; bnc < 2; bnc++)
        if (socket_peak[bnc] > allowed) {
            printf("FAIL: %s: level %.1f dB above the one set\n", what, (socket_peak[bnc] - allowed) / 10.0);
            failures++;
        }
}

/* The level shares registers with both generators: the 10 dB pad with the digits for the dividers, the
 * other pads and the sockets with the PLL and the range of the AF generator. Setting a generator up or
 * changing its frequency never gives more level than is set, at any write. */
static void test_level_with_generators(void)
{
    static const uint8_t digits[] = {KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9};
    uint8_t calibration[0x17];
    uint32_t random = 2955;

    memcpy(calibration, &m.eeprom[0x700], sizeof calibration);
    memset(&m.eeprom[0x700], 0, sizeof calibration);

    delay_hook = pads_go_in;
    app_power_on();
    int level = socket_level(0);
    check_peaks(level, "power-on");
    check_value(level <= -800, 1, "the level after power-on is low"); /* -100 dBm less the socket pad */

    for (int tenths = 0; tenths < 1300; tenths += 7) {
        PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_MINUS, digits[tenths / 1000], digits[tenths / 100 % 10],
              digits[tenths / 10 % 10], KEY_POINT, digits[tenths % 10], KEY_DBM);
        for (int n = 0; n < 8; n++)
            PRESS(KEY_DELETE); /* a level out of range stays on the screen */
        int before[2] = {socket_level(0), socket_level(1)};
        uint8_t atten = LAST_REG(REG_ATTEN) & 0xF8u;

        watch_after_pads();
        synth_set_frequency((int32_t)(40000 + next_random(&random, 99960000)));
        synth_recover();
        modulation_init();
        for (int i = 0; i < 4; i++) {
            modulation_state state = {.deviation = 15000u, .freq = 200u + next_random(&random, 199801u)};

            modulation_apply(&state);
        }
        watch_peaks = 0;
        for (int bnc = 0; bnc < 2; bnc++)
            if (socket_peak[bnc] != before[bnc] || socket_level(bnc) != before[bnc])
                check_value(socket_peak[bnc], before[bnc], "level while the generators change");
        check_value(LAST_REG(REG_ATTEN) & 0xF8u, atten, "attenuator and sockets after the generators change");
        if (tenths % 3 == 0)
            PRESS(KEY_SELECT);
    }

    memcpy(&m.eeprom[0x700], calibration, sizeof calibration);
    app_init();
}

static void read_screen_lines(FILE *f, char lines[][LINE_SIZE], int count)
{
    for (int i = 0; i < count; i++) {
        if (!fgets(lines[i], LINE_SIZE, f))
            lines[i][0] = 0;
        lines[i][strcspn(lines[i], "\r\n")] = 0;
    }
}

/* Our firmware shows the amateur band below the generator frequency (row 3 from column 11) or beside
 * the TX frequency (row 2 from column 25), where the original leaves the place empty. That addition
 * is not counted as a difference. */
#define BAND_ROW_RX 3
#define BAND_ROW_TX 2
#define BAND_FROM_RX (3u + 11u) /* "NN|" comes before the columns */
#define BAND_FROM_TX (3u + 25u)
#define BAND_WIDTH 4u

static void hide_band_name(char *ours, const char *theirs, size_t from)
{
    size_t ours_len = strlen(ours), theirs_len = strlen(theirs);
    bool name = false;

    for (size_t i = from; i < from + BAND_WIDTH && i < ours_len; i++) {
        if (!strchr("0123456789MC ", ours[i]) || (i < theirs_len && theirs[i] != ' '))
            return;
        name |= ours[i] != ' ';
    }
    if (!name)
        return;
    for (size_t i = from; i < from + BAND_WIDTH && i < ours_len; i++)
        ours[i] = ' ';
    while (ours_len > 3u && ours[ours_len - 1] == ' ')
        ours[--ours_len] = 0;
}

static void compare_screen(FILE *reference, int checkpoint)
{
    static const int rows[] = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    char ours[SCREEN_ROWS][LINE_SIZE], theirs[SCREEN_ROWS][LINE_SIZE];

    FILE *tmp = tmpfile();
    machine_print_screen(&m, tmp);
    rewind(tmp);
    read_screen_lines(tmp, ours, SCREEN_ROWS);
    fclose(tmp);
    read_screen_lines(reference, theirs, SCREEN_ROWS);

    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        const char *a = ours[rows[i]], *b = theirs[rows[i]];
        if (rows[i] == BAND_ROW_RX)
            hide_band_name(ours[rows[i]], b, BAND_FROM_RX);
        if (rows[i] == BAND_ROW_TX)
            hide_band_name(ours[rows[i]], b, BAND_FROM_TX);
        if (strcmp(a, b)) {
            printf("FAIL: checkpoint %d row %d\n  reference: %s\n  firmware:  %s\n", checkpoint, rows[i], b, a);
            failures++;
        }
    }
}

static void skip_lines(FILE *f, int count)
{
    char line[LINE_SIZE * 4];
    while (count-- && fgets(line, sizeof line, f))
        ;
}

static void replay(const char *scenario, const char *reference)
{
    char line[128];
    int checkpoints = 0;

    FILE *script = fopen(scenario, "r");
    FILE *golden = fopen(reference, "r");

    if (!script || !golden) {
        puts("FAIL: cannot open scenario or reference");
        failures++;
        return;
    }
    while (fgets(line, sizeof line, script)) {
        int a, b;
        unsigned long long hz;
        if (sscanf(line, "key %d %d", &a, &b) == 2) {
            app_key(KEY_CODE(a, b));
        } else if (sscanf(line, "knob %d", &a) == 1) {
            app_knob((int8_t)a);
        } else if (sscanf(line, "rf %llu", &hz) == 1) {
            machine_set_rf(&m, hz, true);
        } else if (sscanf(line, "adc %d %d", &a, &b) == 2) {
            m.adc[a] = (uint8_t)b;
        } else if (sscanf(line, "run %llu", &hz) == 1) {
            for (unsigned long long i = 0; i < hz / 20000u; i++)
                poll_all();
        } else if (!strncmp(line, "settings", 8))
            skip_lines(golden, 4);
        else if (!strncmp(line, "screen", 6))
            compare_screen(golden, ++checkpoints);
    }
    fclose(script);
    fclose(golden);
    printf("%d checkpoints compared\n", checkpoints);
}

#define KEY_HOLD_CYCLES 200000u /* as in emu2955 */

/* Addresses the instrument to talk until it has no more data, and prints the lines. */
static void print_gpib_replies(void)
{
    int empty = 0;

    while (empty < 2) {
        m.gpib_out_len = 0;
        m.gpib_line_done = false;
        m.gpib_addr_status = 0x02;
        m.gpib_isr2 |= 0x01;
        m.gpib_do_at = m.cpu.cycles + 100;
        for (int i = 0; i < 60000 && !m.gpib_line_done; i++)
            poll_all();
        m.gpib_addr_status = 0;
        m.gpib_isr2 |= 0x01;
        m.gpib_do_at = 0;
        for (int i = 0; i < 20; i++)
            poll_all();
        fwrite(m.gpib_out, 1, m.gpib_out_len, stdout);
        empty = m.gpib_out_len <= 1 ? empty + 1 : 0;
    }
}

static void script_power_on(void)
{
    static bool done;

    if (!done)
        app_power_on();
    done = true;
}

/* Without the real-time model, one pass of the main loop stands for 20000 T-states. */
static void run_script(machine *unused, uint64_t cycles)
{
    (void)unused;
    script_power_on();
    if (m.rt.on)
        run_cycles(cycles);
    else
        for (uint64_t i = 0; i < cycles / 20000u; i++)
            poll_all();
}

/*
 * Runs an emulator script from stdin against the firmware, with the same output. An optional file
 * gives the settings the NOVRAM holds at power-on. The firmware starts before the first line; only
 * with the real-time model it starts with the first line that needs it, as in emu2955, so that the
 * model sees the power-on writes.
 */
static int play_script(const char *eeprom, const char *settings)
{
    char line[128];
    const char *trace = getenv("TRACE");
    int status = 0;

    if (strcmp(eeprom, "-") && !machine_load(eeprom, m.eeprom, sizeof m.eeprom, true)) {
        puts("cannot load EEPROM image");
        return 1;
    }
    if (settings && !machine_load_settings(&m, settings)) {
        puts("cannot load settings");
        return 1;
    }
    if (trace && !(m.trace = fopen(trace, "w"))) {
        perror(trace);
        return 1;
    }
    m.status_in = 0x04;
    level_trace = getenv("LEVEL_TRACE") != NULL;
    while (fgets(line, sizeof line, stdin)) {
        int a, b;
        unsigned addr;
        bool starts_model = !strncmp(line, "realtime", 8) || line[strspn(line, " \t\r\n")] == 0 || line[0] == '#';

        if (!m.rt.on) {
            screen_flush_all();
            if (!starts_model)
                script_power_on();
        }
        if (level_trace && strncmp(line, "run", 3))
            printf("# %s", line);
        script_result result = script_run_line(&m, line, run_script);
        wait_for_bus(); /* the clock of a model just switched on */
        if (result == SCRIPT_FAILED)
            status = 1;
        if (result != SCRIPT_UNKNOWN)
            continue;
        script_power_on();
        if (sscanf(line, "key %d %d", &a, &b) == 2) {
            if (m.rt.on)
                machine_press_key(&m, a, b, KEY_HOLD_CYCLES);
            else
                app_key(KEY_CODE(a, b));
        } else if (sscanf(line, "knob %d", &a) == 1) {
            app_knob((int8_t)a);
        } else if (!strncmp(line, "gpibread", 8)) {
            print_gpib_replies();
        } else if (sscanf(line, "peek %x", &addr) == 1) {
            printf("%04X=%02X\n", addr, hal_read((uint16_t)addr));
        } else {
            fprintf(stderr, "ignored: %s", line);
        }
    }
    if (m.trace)
        fclose(m.trace);
    return status;
}

/* ---- keys, AF counter and TONES by time, at the board's speed -------------------------------- */

static uint8_t polled_keys[32];
static int polled_count;

/* Polls the keys as the main loop does, up to a time, and collects what keys_poll reports. A pass takes
 * pass_us on top of the bus cycles. */
static void poll_keys_until(uint64_t end, uint64_t pass_us)
{
    while (m.cpu.cycles < end) {
        uint8_t code = keys_poll(m.key_irq);

        if (code && polled_count < (int)sizeof polled_keys)
            polled_keys[polled_count++] = code;
        pass_time(pass_us ? ticks(pass_us) : PASS_T);
        machine_tick(&m);
    }
}

static void poll_keys_for(uint64_t us, uint64_t pass_us) { poll_keys_until(m.cpu.cycles + ticks(us), pass_us); }

static void expect_keys(const char *what, const uint8_t *codes, int count)
{
    if (polled_count != count || memcmp(polled_keys, codes, (size_t)count)) {
        printf("FAIL: %s: %d keys counted, expected %d (first %u)\n", what, polled_count, count, polled_keys[0]);
        failures++;
    }
    polled_count = 0;
}

static void test_key_polling(void)
{
    static const uint8_t a_a[] = {KEY_FREQ, KEY_FREQ}, a_b[] = {KEY_FREQ, KEY_LEVEL};
    static const double bounces[] = {0.0, 10.0, 20.0};

    for (uint32_t seed = 1; seed <= 3; seed++)
        for (int pass = 0; pass < 2; pass++)
            for (size_t b = 0; b < sizeof bounces / sizeof bounces[0]; b++) {
                uint64_t pass_us = pass ? 1000u : 0u; /* a quick pass, and a pass that draws */
                const uint8_t one = KEY_FREQ;

                power_on_realtime(seed);
                machine_set_key_bounce(&m, bounces[b]);
                poll_keys_for(20000 + seed * 777, pass_us);
                polled_count = 0;

                if (bounces[b] == 0.0) { /* a short touch counts */
                    machine_press_key(&m, 0, 2, ticks(10000));
                    poll_keys_for(100000, pass_us);
                    expect_keys("a contact of 10 ms", &one, 1);
                }
                machine_press_key(&m, 0, 2, ticks(100000));
                poll_keys_for(300000, pass_us);
                expect_keys("a key that bounces when it is pressed and let go", &one, 1);

                machine_press_key(&m, 0, 2, ticks(2000000));
                poll_keys_for(2300000, pass_us);
                expect_keys("a key held for 2 s", &one, 1);

                if (bounces[b] <= 10.0) { /* 45 ms between: 35 ms are left after the bounce */
                    machine_press_key(&m, 0, 2, ticks(40000));
                    poll_keys_for(85000, pass_us);
                    machine_press_key(&m, 0, 2, ticks(40000));
                    poll_keys_for(300000, pass_us);
                    expect_keys("the same key twice with 45 ms between", a_a, 2);
                }

                machine_press_key(&m, 0, 2, ticks(100000)); /* a second key before the first is let go */
                poll_keys_for(40000, pass_us);
                machine_press_key(&m, 6, 2, ticks(100000));
                poll_keys_for(400000, pass_us);
                expect_keys("a second key while the first is held", a_b, 2);
            }

    /* A worn contact reads open now and then during the scan: never the key beside it. */
    static const uint8_t db[] = {KEY_DB, KEY_DB, KEY_DB, KEY_DB, KEY_DB};

    power_on_realtime(1);
    machine_set_key_worn(&m, 1);
    poll_keys_for(20000, 0);
    polled_count = 0;
    for (int i = 0; i < 5; i++) {
        machine_press_key(&m, 5, 5, ticks(80000 + i * 7000));
        poll_keys_for(250000, i & 1 ? 1000u : 0u);
    }
    expect_keys("a worn contact: the key pressed, not one beside it", db, 5);
    machine_set_key_worn(&m, 0);
    end_realtime();

    /* A row that falls slowly once the scan has moved on to the next column, as through a contact of some
     * resistance: the scan waits for the rows, as the original does, and every press counts. */
    power_on_realtime(1);
    machine_set_key_row_fall(&m, 6.0);
    poll_keys_for(20000, 0);
    polled_count = 0;
    for (int i = 0; i < 5; i++) {
        machine_press_key(&m, 5, 5, ticks(80000 + i * 7000));
        poll_keys_for(250000, i & 1 ? 1000u : 0u);
    }
    expect_keys("a row that falls slowly: every press counts", db, 5);
    machine_set_key_row_fall(&m, 0.0);
    end_realtime();

    /* A light touch closes the contact for a few milliseconds only, or opens it for a moment on the way: it
     * counts once. Two short touches far apart count neither. */
    static const uint8_t one_db[] = {KEY_DB};

    power_on_realtime(1);
    poll_keys_for(20000, 0);
    polled_count = 0;
    machine_press_key(&m, 5, 5, ticks(4000)); /* the latch takes 1 ms of it */
    poll_keys_for(100000, 0);
    expect_keys("a touch of 4 ms counts", one_db, 1);
    machine_press_key(&m, 5, 5, ticks(1500));
    poll_keys_for(2100, 0);
    machine_press_key(&m, 5, 5, ticks(1500));
    poll_keys_for(100000, 0);
    expect_keys("a touch open for a moment on the way counts once", one_db, 1);
    machine_press_key(&m, 5, 5, ticks(1000));
    poll_keys_for(100000, 0);
    machine_press_key(&m, 5, 5, ticks(1000));
    poll_keys_for(100000, 0);
    expect_keys("two touches of 1 ms far apart count neither", one_db, 0);
    end_realtime();
}

/* Plays one press: the times in us at which the contact closes, opens, closes and so on. */
static void play_press(uint8_t code, const uint32_t *changes, int count, uint64_t pass_us)
{
    uint64_t start = m.cpu.cycles + ticks(1000);

    for (int i = 0; i < count / 2; i++) {
        if (i >= KEY_CONTACTS - 1) /* entered ahead of time, so that a slow pass does not stretch a gap */
            poll_keys_until(start + ticks(changes[2 * (i - KEY_CONTACTS + 1) + 1]), pass_us);
        m.rt.keys[i % KEY_CONTACTS] = (key_contact){.row = (code - 1) / 8, .col = (code - 1) % 8,
                                                    .press = start + ticks(changes[2 * i]),
                                                    .release = start + ticks(changes[2 * i + 1])};
    }
    poll_keys_until(start + ticks(changes[count - 1] + 100000), pass_us);
}

/* A contact that opens for a moment just after the latch has woken the scanning, too shortly for the capacitor in
 * front of the latch: no second edge comes, and the scanning must go on by itself. */
static void test_key_contacts_that_open(void)
{
    /* Presses recorded on an instrument, one look every 0.25 ms; those held for longer are cut to 0.2 s. */
    static const struct {
        uint8_t key, count;
        uint32_t changes[20];
    } recorded[] = {
        {KEY_5, 12, {0, 1030, 1230, 2400, 2600, 164430, 164680, 165670, 166430, 171630, 172010, 173010}},
        {KEY_7, 20, {0, 270, 460, 1220, 1420, 3020, 3410, 3640, 4030, 8000, 8250, 9010, 9230, 9420, 9670, 60750, 60980,
                     69580, 70230, 74500}},
        {KEY_9, 12, {0, 1640, 2190, 4200, 4500, 10240, 10630, 53990, 54390, 61110, 61310, 61520}},
        {KEY_8, 10, {0, 1810, 2360, 8210, 9780, 20400, 20840, 33110, 33350, 200000}},
        {KEY_8, 8, {0, 460, 970, 1740, 1970, 3210, 3410, 200000}},
        {KEY_9, 8, {0, 290, 550, 2950, 3790, 12820, 13070, 200000}},
    };
    static const uint32_t passes_us[] = {0, 300, 1000};
    char what[80];

    power_on_realtime(1);
    poll_keys_for(20000, 0);
    polled_count = 0;
    for (size_t p = 0; p < sizeof passes_us / sizeof passes_us[0]; p++) {
        for (size_t i = 0; i < sizeof recorded / sizeof recorded[0]; i++)
            for (int phase = 0; phase < 4; phase++) {
                play_press(recorded[i].key, recorded[i].changes, recorded[i].count, passes_us[p]);
                snprintf(what, sizeof what, "recorded press %d, a pass of %u us", (int)i + 1, (unsigned)passes_us[p]);
                expect_keys(what, &recorded[i].key, 1);
                poll_keys_for(137, 0);
            }
        for (uint32_t open = 200; open <= 6000; open += 100) {
            const uint32_t changes[] = {0, open, open + 200, 60000};
            const uint8_t key = KEY_2;

            play_press(key, changes, 4, passes_us[p]);
            snprintf(what, sizeof what, "a contact open for 0.2 ms after %u us, a pass of %u us", (unsigned)open,
                     (unsigned)passes_us[p]);
            expect_keys(what, &key, 1);
        }
    }
    end_realtime();
}

/* With DG1 every press leaves one debug line: what the scans saw, and whether the key counted. */
static void test_key_debug_messages(void)
{
    power_on_realtime(1);
    poll_keys_for(20000, 0);
    debug_text[0] = 0;
    hal_debug_output(1);
    machine_press_key(&m, 5, 5, ticks(80000));
    poll_keys_for(250000, 0);
    check_value(strstr(debug_text, "key 46 counted") != NULL, 1, "debug line for a key that counted");
    debug_text[0] = 0;
    machine_set_key_worn(&m, 8); /* every look with one column raised sees it open: no scan is sure */
    machine_press_key(&m, 5, 5, ticks(80000));
    poll_keys_for(250000, 0);
    check_value(strstr(debug_text, "key 0 NOT counted") != NULL, 1, "debug line for a key that did not count");
    check_value(strstr(debug_text, "row 5, columns FF in all") != NULL, 1, "debug line: row and columns");
    hal_debug_output(0);
    machine_set_key_worn(&m, 0);
    polled_count = 0;
    end_realtime();
}

/* A key held at power-on that never reads clearly, from a fault in the keyboard, counts as none after 1 s: the
 * instrument starts, and HOLD DISPLAY does not ask for the boot loader. */
static void test_power_on_key_unclear(void)
{
    int calls = boot_loader_calls;
    uint64_t start;

    realtime_machine(1);
    machine_set_key_worn(&m, 8); /* every look with one column raised sees it open: no scan is sure */
    machine_press_key(&m, 5, 0, ticks(3000000)); /* HOLD DISPLAY */
    start = clock_now();
    app_power_on();
    check_near((double)(clock_now() - start) / MACHINE_CPU_HZ, 1.1, 0.15, "power-on with an unclear key: seconds");
    check_value(boot_loader_calls, calls, "no boot loader for an unclear HOLD DISPLAY");
    machine_set_key_worn(&m, 0);
    end_realtime();
}

/* The reading of the AF counter, as the main loop leaves it, after a time. */
static void test_af_counter_time(void)
{
    static const double hz[] = {20.0, 400.0, 1000.0, 15000.0};

    for (size_t i = 0; i < sizeof hz / sizeof hz[0]; i++) {
        double low = 1e9, high = 0.0;
        int readings = 0;

        power_on_realtime(3);
        machine_set_af_input(&m, 0.5, hz[i], 20.0);
        run_us(1500000);
        /* Only the counter, polled at the speed of the main loop. */
        for (uint64_t end = m.cpu.cycles + ticks(2000000); m.cpu.cycles < end;) {
            if (afcounter_poll()) {
                double now = afcounter_hz();

                low = now < low ? now : low;
                high = now > high ? now : high;
                readings++;
            }
            pass_time(PASS_T);
            machine_tick(&m);
        }
        check_near(low, hz[i], hz[i] * 0.01, "AF counter, lowest reading");
        check_near(high, hz[i], hz[i] * 0.01, "AF counter, highest reading");
        check_value(readings >= 7 && readings <= 9, 1, "AF counter renews its reading every quarter second");

        machine_set_af_input(&m, 0.0, hz[i], 20.0);
        run_us(300000);
        check_value(afcounter_hz() > 0.0, 1, "AF counter 0.3 s after the signal is gone: still the last reading");
        run_us(700000);
        check_near(afcounter_hz(), 0.0, 0.0, "AF counter 1 s after the signal is gone");
    }
    end_realtime();
}

/* Short signals with pauses in between. The count stands at 2 in a pause, and the first edge after it
 * copies that 2 to the hold register: it is not a period. What was made of it, 25000.000kHz, was also
 * one character too long for its field, and the z stayed in the line below. */
static void test_af_counter_after_pauses(void)
{
    double highest = 0.0;
    int below = 0;

    power_on_realtime(5);
    for (unsigned i = 0; i < 600; i++) {
        machine_set_af_input(&m, 0.5, 5000.0, 20.0);
        run_us(4000 + i * 7919u % 30000u);
        highest = afcounter_hz() > highest ? afcounter_hz() : highest;
        machine_set_af_input(&m, 0.0, 0.0, 20.0);
        run_us(125000 + i * 104729u % 30000u);
        highest = afcounter_hz() > highest ? afcounter_hz() : highest;
        screen_flush_all();
        below += m.screen[12][0] != ' ';
    }
    check_value(highest > 1000.0 && highest < 5100.0, 1, "AF counter, short signals of 5 kHz: no reading above it");
    check_value(below, 0, "AF counter, short signals: nothing in the line below the reading");
    end_realtime();
}

/* With a poor SINAD the voltmeter steps the trigger gain on its way to the notch filter and back, and
 * the counter gets a false edge every time. */
static void test_af_counter_beside_sinad(void)
{
    static const double hz[] = {20.0, 50.0, 300.0, 790.0, 1000.0, 1210.0, 2500.0, 5000.0};

    for (size_t i = 0; i < sizeof hz / sizeof hz[0]; i++) {
        double low = 1e9, high = 0.0;

        power_on_realtime(4);
        machine_set_af_input(&m, 0.5, hz[i], 3.0);
        run_us(2000000);
        for (int k = 0; k < 40; k++) {
            run_us(100000);
            low = afcounter_hz() < low ? afcounter_hz() : low;
            high = afcounter_hz() > high ? afcounter_hz() : high;
        }
        check_near(low, hz[i], hz[i] * 0.005, "AF counter beside a poor SINAD, lowest reading");
        check_near(high, hz[i], hz[i] * 0.005, "AF counter beside a poor SINAD, highest reading");
    }
    end_realtime();
}

/* The gain in front of the loudspeaker (E03E bits 7 and 1) must not change between the volts and the notch
 * path, or the tone goes loud and soft several times a second. */
static void test_even_tone_beside_sinad(void)
{
    static const double volts[] = {0.005, 0.02, 0.07, 0.12, 0.14, 0.3, 0.5, 0.6, 0.7, 1.0, 1.7, 5.0, 6.0, 8.0, 10.0};
    static const double sinad[] = {0.5, 3.0, 6.0, 10.0, 12.0, 14.0, 20.0, 30.0, 40.0};

    power_on_realtime(6);
    for (size_t v = 0; v < sizeof volts / sizeof volts[0]; v++) {
        for (size_t d = 0; d < sizeof sinad / sizeof sinad[0]; d++) {
            char what[80];
            int steps = 0;

            snprintf(what, sizeof what, "even tone, %g V with %g dB SINAD", volts[v], sinad[d]);
            machine_set_af_input(&m, volts[v], 1000.0, sinad[d]);
            run_us(4000000);
            uint8_t before = m.io[REG_RANGE_E3E - IO_BASE] & 0x82u;
            for (int i = 0; i < 1000; i++) {
                run_us(1000);
                uint8_t now = m.io[REG_RANGE_E3E - IO_BASE] & 0x82u;

                steps += now != before;
                before = now;
            }
            check_value(steps, 0, what);
            check_near(meter_volts(), volts[v], volts[v] * 0.05 + 0.0005, what);
            if (volts[v] >= 0.02)
                check_near(reading_value(READING_RX_SECOND), sinad[d], 0.5, what);
        }
    }
    end_realtime();
}

/* The same with the scope on, at every V/DIV: the scale holds one of the two gains, the other must not
 * change either. */
static void test_even_tone_with_scope(void)
{
    static const double volts[] = {0.05, 0.18, 0.5, 1.5};
    static const double sinad[] = {0.5, 6.0, 12.0, 40.0};

    for (size_t v = 0; v < sizeof volts / sizeof volts[0]; v++) {
        power_on_realtime(8);
        rt_key(KEY_SCOPE);
        for (int scale = 10; scale >= 0; scale--) { /* 20 V to 10 mV */
            for (size_t d = 0; d < sizeof sinad / sizeof sinad[0]; d++) {
                char what[80];
                int steps = 0;

                snprintf(what, sizeof what, "even tone with scope, scale %d, %g V with %g dB", scale, volts[v], sinad[d]);
                machine_set_af_input(&m, volts[v], 1000.0, sinad[d]);
                run_us(3000000);
                uint8_t before = m.io[REG_RANGE_E3E - IO_BASE] & 0x82u;
                for (int i = 0; i < 600; i++) {
                    run_us(1000);
                    uint8_t now = m.io[REG_RANGE_E3E - IO_BASE] & 0x82u;

                    steps += now != before;
                    before = now;
                }
                check_value(steps, 0, what);
                check_value((before & 0x02u) != 0, scale < 6, what); /* the scope's own gain */
                check_near(meter_volts(), volts[v], volts[v] * 0.05 + 0.005, what);
                if (volts[v] >= 0.18 && volts[v] <= 0.5)
                    check_near(reading_value(READING_RX_SECOND), sinad[d], sinad[d] > 30.0 ? 2.0 : 0.6, what); /* few counts */
            }
            rt_key(KEY_SCOPE_VERT_EXPAND);
        }
    }
    end_realtime();
}

/* Two readings near zero make no SINAD, whether nothing is connected or the filter takes the tone away. */
static void test_no_signal(void)
{
    power_on_realtime(7);
    machine_set_af_input(&m, 0.0005, 0.0, 10.0);
    run_us(3000000);
    check_value(screen_has("NO SIGNAL"), 1, "nothing at AF INPUT: no SINAD");
    check_text(readings_get(READING_RX_SECOND), "", "nothing at AF INPUT: no reading over GPIB");
    machine_set_af_input(&m, 0.0012, 20.0, 20.0);
    run_us(3000000);
    check_value(screen_has("NO SIGNAL"), 1, "1.2 mV: no SINAD");
    machine_set_af_input(&m, 0.5, 1000.0, 12.0);
    run_us(3000000);
    check_value(screen_has("NO SIGNAL"), 0, "a tone: SINAD");
    check_near(reading_value(READING_RX_SECOND), 12.0, 0.3, "a tone after the pause: its SINAD");
    machine_set_af_input(&m, 0.0, 0.0, 10.0);
    run_us(3000000);
    check_value(screen_has("NO SIGNAL"), 1, "the tone is gone");

    /* S/N switches the modulation off again and again: these pauses are no loss of the signal. */
    machine_set_af_receiver(&m, 0.5, 30.0);
    rt_key(KEY_SINAD_SN);
    rt_key(KEY_SINAD_SN);
    run_us(6000000);
    for (int i = 0; i < 40; i++) {
        run_us(100000);
        check_value(screen_has("NO SIGNAL"), 0, "S/N with a signal");
    }
    end_realtime();
}

/* The knob passes the ranges of the AF generator's DAC, 1, 2.5 and 10 mV per step, in both directions. */
static void test_af_level_knob(void)
{
    int32_t before;
    int steps = 0;

    tx_store_af_attenuator(0);
    app_init();
    PRESS(KEY_TX, KEY_AF_GEN, KEY_LEVEL, KEY_0, KEY_KHZ);
    PRESS(KEY_AF_GEN, KEY_LEVEL);
    do {
        before = tx_duplex_af_level();
        app_knob_steps(1);
        check_value(tx_duplex_af_level() > before || before == 25500, 1, "AF level, one step up");
        check_value(tx_duplex_af_level() - before <= (before < 2550 ? 10 : (before < 6375 ? 25 : 125)), 1,
                    "AF level, size of a step up");
    } while (tx_duplex_af_level() != before && ++steps < 1000);
    check_value(tx_duplex_af_level(), 25500, "AF level, the knob reaches 2.55 V");
    steps = 0;
    do {
        before = tx_duplex_af_level();
        app_knob_steps(-1);
        check_value(tx_duplex_af_level() < before || before == 0, 1, "AF level, one step down");
    } while (tx_duplex_af_level() != before && ++steps < 1000);
    check_value(tx_duplex_af_level(), 0, "AF level, the knob reaches 0");
    PRESS(KEY_RX);
    app_init();
}

/* A field ends at the right edge of the screen, whatever its text. */
static void test_field_at_the_edge(void)
{
    screen_clear();
    print_field(29, 11, "25000.000kHz", 11);
    screen_flush_all();
    check_value(m.screen[11][39], 'H', "field at the edge: last cell of its line");
    check_value(m.screen[12][0], ' ', "field at the edge: the line below");
    screen_clear();
    print_field(29, 11, "1.000kHz", 11);
    screen_flush_all();
    check_value(m.screen[12][0], ' ', "field at the edge: padding stays in its line");
}

/* The TONES page holds the receiver's tuning, so it opens once the receiver has tuned itself: after
 * three counts, the first of them after the power range relays have settled, about 1.2 s. */
#define TUNED_AFTER_TX_US 1500000u

/* A sequence of the five CCIR tones with the same length each, without pauses, as the transmitter test sends. At 33 ms
 * a sample over a step sometimes comes so close to its tone that it counts with it: in 4 of 720 runs, and which seeds
 * these are depends on where the main loop stands. */
static void test_tones_by_length(void)
{
    static const double sent[] = {1124.0, 1197.0, 1275.0, 1358.0, 1446.0};
    static const unsigned lengths_ms[] = {33, 40, 70, 100}; /* EIA is the shortest standard */
    unsigned close = 0;

    for (size_t l = 0; l < sizeof lengths_ms / sizeof lengths_ms[0]; l++)
        for (uint32_t seed = 1; seed <= 10; seed++) {
            uint8_t near_step = 0;
            char what[64];
            char text[32];

            snprintf(what, sizeof what, "TONES of %u ms, seed %u", lengths_ms[l], seed);
            power_on_realtime(seed);
            machine_set_rf_input(&m, 145500000u, 1000.0, false);
            rt_key(KEY_TX);
            run_us(TUNED_AFTER_TX_US);
            rt_key(KEY_TONES);
            run_us(250000);
            rt_key(KEY_RX); /* CCIR */
            run_us(250000);
            uint8_t traced = l == 1u && seed == 1u; /* with DG1, the counter's samples follow the sequence */

            if (traced) {
                debug_text[0] = 0;
                hal_debug_output(1);
            }
            for (size_t i = 0; i < 5; i++) {
                machine_set_rf_modulation(&m, 3.0, sent[i]);
                run_us(lengths_ms[l] * 1000u);
            }
            machine_set_rf_modulation(&m, 0.0, 1000.0);
            run_us(2000000);
            if (traced) {
                hal_debug_output(0);
                check_value(strncmp(debug_text, "tones 0 ", 8) == 0, 1, "TONES: the counter's samples with DG1");
            }
            for (uint8_t i = 0; i < 5; i++) {
                tones_received_text(i, text);
                double hz = strtod(text, NULL) * 1000.0;

                if (lengths_ms[l] < 40u && fabs(hz - sent[i]) > sent[i] * 0.01 && fabs(hz - sent[i]) < sent[i] * 0.02)
                    near_step = 1;
                else
                    check_near(hz, sent[i], lengths_ms[l] < 40u ? sent[i] * 0.01 : 6.0, what);
            }
            close += near_step;
            tones_received_text(5, text);
            check_text(text, "", what);
        }
    check_value(close <= 1, 1, "TONES of 33 ms: runs with a tone 1 to 2 % off, at most 1 of 10");
    end_realtime();
}

/* Tones of 25 ms, the shortest in the specification, as the instrument counts them: over ten periods above about
 * 900 Hz, so that a sample comes only every 3 to 11 ms. One of them
 * reaches over the step to the next tone, and after a pause the first is only a part of ten periods. A tone
 * of 930 Hz then has one clean sample only; the decoder asked for two and lost it, or the first tone of ZVEI.
 * Which seeds go wrong depends on where the main loop stands, so any change of timing elsewhere picks others. Of 1080
 * runs 2.2 % went wrong with CCIR 0-11, 0.3 % with ZVEI 1-5, 1.7 % with DZVEI low and 7.6 % with pauses of 30 ms.
 * The limits leave about 3 % that such a change fails this test by chance. With two samples asked for, 7 to 12 of
 * 12 seeds go wrong in all of these but ZVEI 1-5. */
static void test_tones_of_25_ms(void)
{
    static const struct {
        const char *name;
        uint8_t key;
        uint8_t high_before; /* a high tone before: the counter counts ten periods */
        unsigned ms, pause_ms; /* of a tone, between the tones */
        unsigned allowed; /* seeds of 12 that may go wrong: rare disturbances that the original fails as well */
        size_t count;
        double hz[12];
    } cases[] = {
        {"CCIR 0-11", KEY_RX, 1, 25, 0, 2, 12, {1981.0, 1124.0, 1197.0, 1275.0, 1358.0, 1446.0, 1540.0, 1640.0, 1747.0, 1860.0,
                                      2400.0, 930.0}},
        {"ZVEI 1-5", KEY_DUPLEX, 1, 25, 0, 1, 5, {1060.6, 1160.0, 1270.0, 1400.0, 1530.0}},
        {"DZVEI low", KEY_TONES, 1, 25, 0, 1, 5, {970.0, 2600.0, 885.0, 1060.6, 825.0}},
        /* Shorter than the standard with pauses: after a pause the counter may stand still and then give two
         * parts, which leave no clean sample of a tone of 25 ms. */
        {"ZVEI 1-5, pauses of 30 ms", KEY_DUPLEX, 1, 25, 30, 3, 5, {1060.6, 1160.0, 1270.0, 1400.0, 1530.0}},
        /* After the last count, far too low, the counter may go over to the slow clock and show no pause. */
        {"CCIR 1-5, pauses of 100 ms", KEY_RX, 1, 100, 100, 0, 5, {1124.0, 1197.0, 1275.0, 1358.0, 1446.0}},
        /* Over single periods the first count after a pause is a part of one: a tone of its own once. */
        {"DZVEI 12-14 mixed, 70 ms", KEY_TONES, 0, 70, 0, 0, 6, {885.0, 2200.0, 825.0, 1400.0, 810.0, 2000.0}},
        /* Over single periods 1.8 % apart: settled samples are much closer than that. */
        {"DZVEI 13 and 14", KEY_TONES, 1, 70, 0, 0, 3, {825.0, 810.0, 2200.0}},
        /* At 2400 Hz to 885 Hz an edge of its own may split a count in two parts, one of them above the range;
         * rarely in two halves alike, which look like a tone. */
        {"ZVEI 12-14 mixed, 70 ms", KEY_DUPLEX, 1, 70, 0, 1, 6, {970.0, 2400.0, 885.0, 1530.0, 2600.0, 2200.0}},
    };

    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        unsigned wrong = 0;
        char what[64];

        for (uint32_t seed = 1; seed <= 12; seed++) {
            char text[32];
            uint8_t right = 1;

            power_on_realtime(seed);
            machine_set_rf_input(&m, 145500000u, 1000.0, false);
            rt_key(KEY_TX);
            if (cases[c].high_before) /* the counter goes over to ten periods, as on the instrument */
                machine_set_rf_modulation(&m, 3.0, 2400.0);
            run_us(TUNED_AFTER_TX_US);
            machine_set_rf_modulation(&m, 0.0, 1000.0);
            rt_key(KEY_TONES);
            run_us(250000);
            rt_key(cases[c].key);
            run_us(250000 + seed * 3217u);
            for (size_t i = 0; i < cases[c].count; i++) {
                if (i && cases[c].pause_ms) {
                    machine_set_rf_modulation(&m, 0.0, 1000.0);
                    run_us(cases[c].pause_ms * 1000u);
                }
                machine_set_rf_modulation(&m, 3.0, cases[c].hz[i]);
                run_us(cases[c].ms * 1000u);
            }
            machine_set_rf_modulation(&m, 0.0, 1000.0);
            run_us(2000000);
            uint8_t step = cases[c].pause_ms ? 2u : 1u; /* a pause is an entry, which reads empty */

            for (uint8_t i = 0; i < cases[c].count; i++) {
                double hz;

                tones_received_text((uint8_t)(i * step), text);
                hz = strtod(text, NULL) * (strchr(text, 'k') ? 1000.0 : 1.0);
                if (hz < cases[c].hz[i] * 0.99 || hz > cases[c].hz[i] * 1.01) {
                    printf("note: TONES, %s, seed %u: %g, expected %g\n", cases[c].name, seed, hz, cases[c].hz[i]);
                    right = 0;
                }
            }
            tones_received_text((uint8_t)((cases[c].count - 1u) * step + 1u), text);
            if (text[0]) {
                printf("note: TONES, %s, seed %u: '%s' after the last\n", cases[c].name, seed, text);
                right = 0;
            }
            wrong += !right;
        }
        snprintf(what, sizeof what, "TONES, %s: seeds wrong at most %u", cases[c].name, cases[c].allowed);
        check_value(wrong <= cases[c].allowed, 1, what);
    }
    end_realtime();
}

/* Counts that the instrument got wrong at a step: the trigger missed two edges at 1124 Hz to 1197 Hz (920.8 Hz),
 * or an edge of its own after 2400 Hz to 885 Hz whose short part the firmware missed (983.9 Hz). Such a single
 * sample is left out; it was taken as a tone, or as half of one count with the tone after it (520.4 Hz). */
static void test_tones_disturbed(void)
{
    static const struct {
        const char *name;
        uint8_t key;
        unsigned ms;
        uint8_t at; /* the tone whose step is disturbed */
        int missed;
        double extra_us; /* 0: none; else from here on, 700 us later for each seed */
        bool lost; /* the part before the extra edge */
        unsigned allowed; /* seeds of 12 that may go wrong, as in test_tones_of_25_ms */
        size_t count;
        double hz[6];
    } cases[] = {
        {"edges missed", KEY_RX, 25, 2, 2, 0.0, false, 0, 5, {1981.0, 1124.0, 1197.0, 1275.0, 1358.0}},
        {"part missed", KEY_DUPLEX, 70, 2, 0, 1000.0, true, 0, 4, {970.0, 2400.0, 885.0, 1530.0}},
        {"part above the range before a pause", KEY_RX, 25, 2, 0, 1000.0, false, 1, 3, {1860.0, 2400.0, 930.0}},
    };

    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        unsigned wrong = 0;
        char what[80];

        for (uint32_t seed = 1; seed <= 12; seed++) {
            char text[32];
            uint8_t right = 1;

            /* On a whole second, or the phase of the tones depends on how long the tests before took. */
            m.cpu.cycles += ticks(1000000) - m.cpu.cycles % ticks(1000000);
            power_on_realtime(seed);
            machine_set_rf_input(&m, 145500000u, 1000.0, false);
            rt_key(KEY_TX);
            machine_set_rf_modulation(&m, 3.0, 2400.0);
            run_us(TUNED_AFTER_TX_US);
            machine_set_rf_modulation(&m, 0.0, 1000.0);
            rt_key(KEY_TONES);
            run_us(250000);
            rt_key(cases[c].key);
            run_us(250000 + seed * 3217u);
            for (size_t i = 0; i < cases[c].count; i++) {
                if (i == cases[c].at) {
                    double extra = cases[c].extra_us > 0.0 ? cases[c].extra_us + 700.0 * seed : 0.0;

                    machine_af_counter_disturb(&m, cases[c].missed, extra, cases[c].lost);
                }
                machine_set_rf_modulation(&m, 3.0, cases[c].hz[i]);
                run_us(cases[c].ms * 1000u);
            }
            machine_set_rf_modulation(&m, 0.0, 1000.0);
            run_us(2000000);
            for (uint8_t i = 0; i < cases[c].count; i++) {
                double hz;

                tones_received_text(i, text);
                hz = strtod(text, NULL) * (strchr(text, 'k') ? 1000.0 : 1.0);
                if (hz < cases[c].hz[i] * 0.99 || hz > cases[c].hz[i] * 1.01) {
                    printf("note: TONES, %s, seed %u: %g, expected %g\n", cases[c].name, seed, hz, cases[c].hz[i]);
                    right = 0;
                }
            }
            tones_received_text((uint8_t)cases[c].count, text);
            if (text[0]) {
                printf("note: TONES, %s, seed %u: '%s' after the last\n", cases[c].name, seed, text);
                right = 0;
            }
            wrong += !right;
        }
        snprintf(what, sizeof what, "TONES, %s: seeds wrong at most %u", cases[c].name, cases[c].allowed);
        check_value(wrong <= cases[c].allowed, 1, what);
    }
    end_realtime();
}

/* One tone of 70 s, more periods than 16 bits count. The count ran over to 0 and the mean divided by it; the rest
 * of the tone still came through, so only a build with -fsanitize=float-divide-by-zero tells the difference. */
static void test_long_tone(void)
{
    char text[32];

    power_on_realtime(1);
    machine_set_rf_input(&m, 145500000u, 1000.0, false);
    rt_key(KEY_TX);
    run_us(TUNED_AFTER_TX_US);
    rt_key(KEY_TONES);
    run_us(250000);
    rt_key(KEY_RX); /* CCIR */
    run_us(250000);
    machine_set_rf_modulation(&m, 3.0, 1124.0);
    run_us(70000000);
    machine_set_rf_modulation(&m, 0.0, 1000.0);
    run_us(2000000);
    tones_received_text(0, text);
    check_near(strtod(text, NULL) * 1000.0, 1124.0, 6.0, "a tone of 70 s");
    tones_received_text(1, text);
    check_text(text, "", "a tone of 70 s, alone");
    end_realtime();
}

/*
 * ---- the screen buffer and the VARIABLE control ----------------------------------------------
 */

/* Every cell of the screen as the instrument holds it, after what the firmware still keeps back is sent. */
static void screen_snapshot(uint8_t out[SCREEN_ROWS][SCREEN_COLS])
{
    screen_flush_all();
    memcpy(out, m.screen, sizeof m.screen);
}

static unsigned screen_cells_differing(uint8_t a[SCREEN_ROWS][SCREEN_COLS], uint8_t b[SCREEN_ROWS][SCREEN_COLS])
{
    unsigned count = 0;

    for (int row = 0; row < SCREEN_ROWS; row++)
        for (int col = 0; col < SCREEN_COLS; col++)
            count += a[row][col] != b[row][col];
    return count;
}

/* The screens a knob turns the settings on, as keys reach them. */
static const struct {
    const char *name;
    uint8_t keys[5];
    uint8_t count;
} knob_screens[] = {
    {"RX, GEN FREQ", {KEY_RF_GEN, KEY_FREQ}, 2},
    {"RX, GEN LEVEL", {KEY_RF_GEN, KEY_LEVEL}, 2},
    {"RX, MOD FREQ", {KEY_SET_MOD, KEY_FREQ}, 2},
    {"RX, MOD LEVEL", {KEY_SET_MOD, KEY_LEVEL}, 2},
    {"TX, AF GEN FREQ", {KEY_TX, KEY_AF_GEN, KEY_FREQ}, 3},
    {"TX, AF GEN LEVEL", {KEY_TX, KEY_AF_GEN, KEY_LEVEL}, 3},
    {"DUPLEX, GEN FREQ", {KEY_DUPLEX, KEY_RF_GEN, KEY_FREQ}, 3},
    {"DUPLEX, GEN LEVEL", {KEY_DUPLEX, KEY_RF_GEN, KEY_LEVEL}, 3},
    {"DUPLEX, AF GEN LEVEL", {KEY_DUPLEX, KEY_AF_GEN, KEY_LEVEL}, 3},
};

static void open_knob_screen(size_t index)
{
    app_init();
    poll_all();
    press(knob_screens[index].keys, knob_screens[index].count);
    for (int i = 0; i < 1500; i++)
        poll_all(); /* readings settle; the AF counter waits 0.5 s before it reports no signal */
}

/* A step of the knob sends only the cells that end up different, and a screen at rest sends nothing. */
static void test_screen_sends_changes_only(void)
{
    static uint8_t before[SCREEN_ROWS][SCREEN_COLS], after[SCREEN_ROWS][SCREEN_COLS];

    for (size_t i = 0; i < sizeof knob_screens / sizeof knob_screens[0]; i++) {
        char what[64];
        unsigned written, changed;

        open_knob_screen(i);
        run_us(5000000); /* the receiver has got to its frequency after power-on */
        screen_snapshot(before);
        screen_char_writes = 0;
        for (int n = 0; n < 1000; n++)
            poll_all();
        snprintf(what, sizeof what, "%s: characters sent in 1000 passes at rest", knob_screens[i].name);
        check_value((int)screen_char_writes, 0, what);

        screen_snapshot(before);
        screen_char_writes = 0;
        app_knob(1);
        poll_all();
        screen_snapshot(after);
        written = screen_char_writes;
        changed = screen_cells_differing(before, after);
        snprintf(what, sizeof what, "%s: a step changes something", knob_screens[i].name);
        check_value(changed > 0, 1, what);
        snprintf(what, sizeof what, "%s: characters sent for one step", knob_screens[i].name);
        check_value((int)written, (int)changed, what);
    }
}

/* What is sent is taken from the copy: a wrong character in the screen memory is put right by a clear. */
static void test_screen_heals(void)
{
    static uint8_t good[SCREEN_ROWS][SCREEN_COLS], now[SCREEN_ROWS][SCREEN_COLS];

    m.eeprom[0x6BB] = 0; /* PO allowed */
    app_init();
    machine_gpib_set_remote(&m, true);
    gpib_send_line("RS"); /* the instrument stays addressed from here on, with ADR on the screen */
    screen_snapshot(good);

    /* Not through the firmware: the cell holds something else, as after power-on or a noisy bus. */
    m.screen[5][7] = good[5][7] ^ 0x15u;
    screen_snapshot(now);
    check_value(screen_cells_differing(good, now), 1, "a changed cell stays until something draws it again");
    gpib_send_line("RS");
    for (int i = 0; i < 5; i++)
        poll_all();
    screen_snapshot(now);
    check_value(screen_cells_differing(good, now), 0, "RS puts a wrong character right");

    app_init(); /* a device clear */
    for (int i = 0; i < 50; i++)
        poll_all();
    screen_snapshot(good);
    m.screen[20][30] = good[20][30] ^ 0x2Au;
    app_init();
    for (int i = 0; i < 50; i++)
        poll_all();
    screen_snapshot(now);
    check_value(screen_cells_differing(good, now), 0, "a device clear puts a wrong character right");

    /* PO to the screen memory: the cell it wrote is drawn again from the copy. */
    screen_snapshot(good);
    screen_char_writes = 0;
    gpib_send_line("PO57381,90"); /* a character, at the position the firmware left */
    for (int i = 0; i < 5; i++)
        poll_all();
    screen_snapshot(now);
    check_value(screen_char_writes >= SCREEN_ROWS * SCREEN_COLS, 1, "PO to the screen memory: all of it sent again");
    /* The indicators of the bus come and go with the commands; the rows above them are the test's. */
    check_value(memcmp(good, now, 12u * SCREEN_COLS), 0, "a cell written with PO is put right");
    machine_gpib_set_remote(&m, false);
}

/* A screen is sent in parts of a fraction of a millisecond, so that the measurements go on. */
static void test_screen_sent_in_parts(void)
{
    static uint8_t wanted[SCREEN_ROWS][SCREEN_COLS], got[SCREEN_ROWS][SCREEN_COLS];
    uint32_t longest = 0;
    int calls = 0;

    power_on_realtime(1);
    run_us(300000);
    screen_flush_all();
    screen_clear();
    screen_print(3, 4, "A WHOLE NEW SCREEN");
    for (uint8_t row = 6; row < SCREEN_ROWS; row++)
        screen_print(0, row, "1234567890123456789012345678901234567890");
    screen_char_writes = 0;
    while (screen_char_writes < SCREEN_ROWS * SCREEN_COLS && calls < 1000) {
        uint32_t start = hal_micros();

        screen_flush();
        hal_read(REG_KEY_ROWS); /* the writes have reached the screen */
        if (hal_micros() - start > longest)
            longest = hal_micros() - start;
        calls++;
    }
    check_value(longest < 1000u, 1, "one part of a screen takes less than 1 ms");
    check_value(calls > 20, 1, "a whole screen needs many parts");
    check_value((int)screen_char_writes, SCREEN_ROWS * SCREEN_COLS, "every character of a new screen is sent once");
    screen_flush();
    check_value((int)screen_char_writes, SCREEN_ROWS * SCREEN_COLS, "nothing more after the last part");

    memcpy(wanted, m.screen, sizeof wanted);
    screen_reset(); /* what the firmware wants is blank again, everything is sent again */
    screen_flush_all();
    memcpy(got, m.screen, sizeof got);
    check_value(screen_cells_differing(wanted, got) > 100, 1, "a reset blanks the screen");
    end_realtime();
}

/* The CW greeting borrows the filter switch, even when HELP was opened with the wide filter. */
static void test_help_shack(void)
{
    power_on_realtime(1);
    PRESS(KEY_AF_LOW_PASS, KEY_HELP, KEY_1, KEY_3, KEY_RX, KEY_1, KEY_3, KEY_3, KEY_7);
    check_row(0, "RECEIVER TEST HELP", "1337 ignored on a text page");
    PRESS(KEY_HOLD_DISPLAY, KEY_3, KEY_7, KEY_1, KEY_3, KEY_DELETE, KEY_3, KEY_7);
    check_row(0, "HELP", "leaving the menu or another key interrupts 1337");

    uint8_t filter = LAST_REG(REG_AF_FILTER);
    uint32_t *writes = &m.io_writes[REG_AF_FILTER - IO_BASE];
    uint32_t before = *writes;
    PRESS(KEY_1, KEY_1, KEY_3, KEY_3, KEY_7);
    run_us(200000);
    check_row(8, "CQ CQ DK3JF K", "the call above Moeppel");
    check_row(30, "73 DE MOEPPEL", "the sign-off below the radio");
    check_value(*writes, before, "the greeting starts in silence");
    run_us(450000); /* the first dash of C ended at 600 ms */
    check_near(*writes - before, 480, 2, "800 Hz for 300 ms");
    check_value(LAST_REG(REG_AF_FILTER), filter, "wide filter in the gap");
    run_us(100000);
    check_value(m.screen[9][13], SCREEN_CURSOR, "the cursor follows C on the top line");
    check_value(LAST_REG(REG_AF_FILTER) & 4, 4, "first dot of C");
    PRESS(KEY_HOLD_DISPLAY);
    check_value(LAST_REG(REG_AF_FILTER), filter, "leaving during CW restores the filter");
    check_row(0, "HELP", "one key back to HELP");

    PRESS(KEY_1, KEY_3, KEY_3, KEY_7);
    run_us(15800000);
    check_value(m.screen[9][25], ' ', "the cursor has left K");
    check_value(m.screen[31][13], SCREEN_CURSOR, "the cursor follows 7 on the bottom line");
    check_value(LAST_REG(REG_AF_FILTER) & 4, 4, "first dash of the sign-off");
    run_us(12600000);
    before = *writes;
    run_us(13000000);
    check_value(*writes, before, "the greeting does not repeat on its own");
    PRESS(KEY_SCOPE_REPEAT);
    run_us(400000);
    check_value(*writes > before, 1, "REP starts the greeting again");
    machine_set_overheat(&m, true);
    run_us(300000);
    check_value(overload_active(), 1, "the overload warning takes over from CW");
    check_value(LAST_REG(REG_AF_FILTER), filter, "no CW under the warning");
    machine_set_overheat(&m, false);
    run_us(300000);
    check_row(8, "CQ CQ DK3JF K", "the call returns after the warning");
    check_row(30, "73 DE MOEPPEL", "the sign-off returns after the warning");
    PRESS(KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY);
    check_value(help_active(), 0, "HELP closes normally after the greeting");
    end_realtime();
}

/* At the first wait of the overload warning: the warning is on the screen, the hint under the letters too. */
static void check_overload_screen(void)
{
    int found = 0;

    for (int row = 0; row < SCREEN_ROWS; row++)
        for (int col = 0; col + 3 <= SCREEN_COLS; col++)
            found |= !memcmp(&m.screen[row][col], "PAD", 3) || !memcmp(&m.screen[row][col], "BNC", 3);
    check_value(found, 1, "the overload warning is on the screen before it waits");
}

/* Before the waits of the overload warning the warning is on the screen whole, though the screen
 * is sent in parts: the waits stop the main loop. */
static void test_screen_before_overload_wait(void)
{
    power_on_realtime(1);
    run_us(300000);
    delay_hook = check_overload_screen;
    machine_set_overheat(&m, true);
    run_us(300000);
    check_value(delay_hook == 0, 1, "the overload warning waits");
    delay_hook = 0;
    machine_set_overheat(&m, false);
    run_us(300000);
    end_realtime();
}

/* The warning tone goes out through the band pass: its pitches must lie in it, 1.6 to 3.4 kHz. */
static void test_overload_tone_pitch(void)
{
    power_on_realtime(1);
    run_us(300000);
    machine_set_overheat(&m, true);
    short_wait_min = short_wait_max = 0;
    watch_short_waits = 1;
    run_us(3000000);
    watch_short_waits = 0;
    check_value(short_wait_min >= 147u && short_wait_max <= 312u, 1, "the warning tone lies in the band pass");
    check_value(short_wait_max >= 290u, 1, "the warning tone sounds");
    machine_set_overheat(&m, false);
    run_us(300000);
    end_realtime();
}

/* DS stops the drawing: what was drawn before is sent, what comes after is lost. */
static void test_screen_output_off(void)
{
    app_init();
    poll_all();
    screen_put(30, 20, 'Q');
    screen_set_output(0);
    check_value(m.screen[20][30], 'Q', "what was drawn before DS is on the screen");
    screen_put(30, 20, 'R');
    screen_set_output(1);
    screen_flush_all();
    check_value(m.screen[20][30], 'Q', "what is drawn while the output is off is lost");
    app_init();
    poll_all();
}

/* The state after a number of knob steps: the settings, the registers and what is on the screen. */
typedef struct {
    instrument_settings settings;
    uint8_t io[IO_SIZE];
    uint8_t screen[SCREEN_ROWS][SCREEN_COLS];
    int level[2];
} knob_result;

static void take_knob_result(knob_result *out)
{
    screen_flush_all();
    memset(out, 0, sizeof *out);
    app_get_settings(&out->settings);
    memcpy(out->io, m.io, sizeof out->io);
    memcpy(out->screen, m.screen, sizeof out->screen);
    out->level[0] = socket_level(0);
    out->level[1] = socket_level(1);
}

/* The settings and the screen only: the level pads may differ in how they are put in (hysteresis). */
static int knob_results_differ(const knob_result *a, const knob_result *b, int with_registers)
{
    if (memcmp(&a->settings, &b->settings, sizeof a->settings) || memcmp(a->screen, b->screen, sizeof a->screen)
        || a->level[0] != b->level[0] || a->level[1] != b->level[1])
        return 1;
    return with_registers && memcmp(a->io, b->io, sizeof a->io);
}

/* Several steps in one go end where single steps end: limits, step sizes and DAC steps included. */
static void test_knob_steps_at_once(void)
{
    static const int counts[] = {1, 7, -3, 37, -120, 200, 1500, -1500};
    static knob_result single, together;
    uint8_t calibration[0x17];

    memcpy(calibration, &m.eeprom[0x700], sizeof calibration);
    memset(&m.eeprom[0x700], 0, sizeof calibration); /* levels read off the registers */
    for (size_t i = 0; i < sizeof knob_screens / sizeof knob_screens[0]; i++) {
        for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
            char what[96];
            int steps = counts[c];

            open_knob_screen(i);
            for (int n = 0; n < (steps < 0 ? -steps : steps); n++)
                app_knob(steps < 0 ? -1 : 1);
            poll_all();
            take_knob_result(&single);

            open_knob_screen(i);
            app_knob_steps(steps);
            poll_all();
            take_knob_result(&together);
            snprintf(what, sizeof what, "%s: %d steps at once", knob_screens[i].name, steps);
            check_value(knob_results_differ(&single, &together, strstr(knob_screens[i].name, "LEVEL") == NULL), 0, what);
        }
    }
    memcpy(&m.eeprom[0x700], calibration, sizeof calibration);
    app_init();
    poll_all();
}

/* The hardware is set once for all the steps of a pass, not once for each. */
static void test_knob_steps_set_hardware_once(void)
{
    static const size_t screens[] = {0, 2, 4, 6}; /* the frequencies: they load the generator dividers */
    char one[sizeof synth_writes];

    for (size_t k = 0; k < sizeof screens / sizeof screens[0]; k++) {
        char what[96];

        open_knob_screen(screens[k]);
        CAPTURE_SYNTH(app_knob(1));
        snprintf(one, sizeof one, "%s", synth_writes);
        size_t one_len = synth_writes_len;
        open_knob_screen(screens[k]);
        CAPTURE_SYNTH(app_knob_steps(200));
        snprintf(what, sizeof what, "%s: generator writes for 200 steps at once", knob_screens[screens[k]].name);
        if (knob_screens[screens[k]].keys[0] == KEY_RF_GEN || knob_screens[screens[k]].keys[0] == KEY_DUPLEX)
            check_value((int)synth_writes_len, (int)one_len, what);
        else
            check_value(synth_writes_len <= one_len, 1, what); /* the modulation frequency is not in the dividers */
    }
}

/* The level goes to the end of a turn in one change, with no socket above the higher of both levels. */
static void test_knob_steps_no_level_peaks(void)
{
    static const int counts[] = {1, 50, -50, 400, -400, 3000, -3000};
    uint8_t calibration[0x17];

    memcpy(calibration, &m.eeprom[0x700], sizeof calibration);
    memset(&m.eeprom[0x700], 0, sizeof calibration);
    worst_peak = level_moves = 0;
    for (int bnc = 0; bnc < 2; bnc++) {
        app_init();
        PRESS(KEY_RF_GEN, KEY_LEVEL);
        if (bnc)
            PRESS(KEY_SELECT);
        for (int round = 0; round < 3; round++)
            for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
                int before[2];

                for (int s = 0; s < 2; s++)
                    before[s] = socket_peak[s] = socket_level(s);
                watch_peaks = 1;
                app_knob_steps(counts[c]);
                watch_peaks = 0;
                for (int s = 0; s < 2; s++) {
                    int after = socket_level(s), over = socket_peak[s] - (after > before[s] ? after : before[s]);

                    level_moves += after != before[s];
                    if (over > worst_peak)
                        worst_peak = over;
                }
            }
    }
    if (worst_peak || level_moves < 10) {
        printf("FAIL: level peak of %d.%d dB with several knob steps at once, %d level changes\n", worst_peak / 10,
               worst_peak % 10, level_moves);
        failures++;
    }
    memcpy(&m.eeprom[0x700], calibration, sizeof calibration);
    app_init();
    poll_all();
}

/* In the menus the steps add up the same way: the field of the register menu, an attenuator in HELP. */
static void test_knob_steps_in_menus(void)
{
    static const int counts[] = {1, 5, -3, 50, -77, 400};
    static const struct {
        const char *name;
        uint8_t keys[8];
        uint8_t count;
    } menus[] = {
        {"register menu", {KEY_HELP, KEY_BAR_CHART, KEY_HELP, KEY_2, KEY_9, KEY_5, KEY_TONES}, 7},
        {"attenuator in HELP", {KEY_HELP, KEY_BAR_CHART, KEY_DUPLEX}, 3},
    };
    static uint8_t single[SCREEN_ROWS][SCREEN_COLS], together[SCREEN_ROWS][SCREEN_COLS];
    static uint8_t eeprom[sizeof m.eeprom];

    memcpy(eeprom, m.eeprom, sizeof eeprom);
    for (size_t i = 0; i < sizeof menus / sizeof menus[0]; i++)
        for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
            char what[96];
            int steps = counts[c];

            memcpy(m.eeprom, eeprom, sizeof eeprom);
            app_init();
            poll_all();
            press(menus[i].keys, menus[i].count);
            poll_all();
            for (int n = 0; n < (steps < 0 ? -steps : steps); n++)
                app_knob(steps < 0 ? -1 : 1);
            poll_all();
            screen_snapshot(single);

            memcpy(m.eeprom, eeprom, sizeof eeprom);
            app_init();
            poll_all();
            press(menus[i].keys, menus[i].count);
            poll_all();
            app_knob_steps(steps);
            poll_all();
            screen_snapshot(together);
            snprintf(what, sizeof what, "%s: %d steps at once", menus[i].name, steps);
            check_value(screen_cells_differing(single, together), 0, what);
            check_value(regmenu_active() || help_active(), 1, what);

        }
    memcpy(m.eeprom, eeprom, sizeof eeprom);
    app_init();
    poll_all();
}

/* The RV reading adds up all the steps, however they arrive. */
static void test_knob_steps_counted_for_gpib(void)
{
    char line[32];

    app_init();
    poll_all();
    machine_gpib_set_remote(&m, true);
    PRESS(KEY_RF_GEN, KEY_FREQ);
    gpib_send_line("RV"); /* resets the count */
    gpib_read_line(line, sizeof line);
    app_knob_steps(40);
    app_knob(-1);
    app_knob_steps(-9);
    gpib_send_line("RV");
    gpib_read_line(line, sizeof line);
    check_text(line, "30", "RV: 40 and 10 steps back");
    machine_gpib_set_remote(&m, false);
}

/* The turn of the knob in the real-time model: one step every 2.5 ms for half a second. */
typedef struct {
    machine_state hardware;
    instrument_settings settings;
    uint8_t screen[SCREEN_ROWS][SCREEN_COLS];
    uint64_t turning_us; /* from the first step to the last, as the instrument lived it */
} turn_result;

static turn_result turn_knob(size_t screen_index, int steps, int spaced)
{
    turn_result result;

    power_on_realtime(1);
    machine_set_af_input(&m, 0.5, 1000.0, 20.0);
    run_us(1000000);
    for (uint8_t n = 0; n < knob_screens[screen_index].count; n++) {
        machine_press_key(&m, (knob_screens[screen_index].keys[n] - 1) / 8, (knob_screens[screen_index].keys[n] - 1) % 8,
                          KEY_HOLD_CYCLES);
        run_us(200000);
    }
    run_us(1000000); /* DUPLEX shows the counter's reading once a second one agrees */
    uint32_t start = hal_micros();

    for (int i = 0; i < steps; i++) {
        knob_pending++;
        run_us(spaced ? 200000 : 2500);
    }
    result.turning_us = hal_micros() - start;
    run_us(50000);
    result.hardware = rt_state();
    memset(&result.settings, 0, sizeof result.settings);
    app_get_settings(&result.settings);
    screen_flush_all();
    memcpy(result.screen, m.screen, sizeof result.screen);
    end_realtime();
    return result;
}

/* 200 steps in half a second: 50 ms after the last one the display and the hardware stand where
 * single steps, each waited for, would have put them. */
static void test_knob_follows_the_turn(void)
{
    static const size_t screens[] = {0, 1, 6, 7, 4, 5, 8};

    for (size_t k = 0; k < sizeof screens / sizeof screens[0]; k++) {
        char what[96];
        turn_result fast = turn_knob(screens[k], 200, 0);
        turn_result slow = turn_knob(screens[k], 200, 1);

        snprintf(what, sizeof what, "%s: 200 steps in 0.5 s take less than 0.7 s", knob_screens[screens[k]].name);
        check_value(fast.turning_us < 700000u, 1, what); /* a queue of steps would take seconds */
        snprintf(what, sizeof what, "%s: screen 50 ms after 200 steps", knob_screens[screens[k]].name);
        check_value(memcmp(fast.screen, slow.screen, 6u * SCREEN_COLS), 0, what); /* the settings, not the readings */
        snprintf(what, sizeof what, "%s: settings 50 ms after 200 steps", knob_screens[screens[k]].name);
        check_value(memcmp(&fast.settings, &slow.settings, sizeof fast.settings), 0, what);
        snprintf(what, sizeof what, "%s: generator frequency 50 ms after 200 steps", knob_screens[screens[k]].name);
        check_near(fast.hardware.generator_hz, slow.hardware.generator_hz, 0.001, what);
        snprintf(what, sizeof what, "%s: generator level 50 ms after 200 steps", knob_screens[screens[k]].name);
        check_near(fast.hardware.generator_dbm, slow.hardware.generator_dbm, 0.06, what);
        snprintf(what, sizeof what, "%s: AF generator 50 ms after 200 steps", knob_screens[screens[k]].name);
        check_near(fast.hardware.af_generator_hz, slow.hardware.af_generator_hz, 0.001, what);
    }
}

/* ---- frequency response correction (response.c) --------------------------------------------- */

#define RESPONSE_ERROR_BITS 0x2F

typedef struct {
    uint8_t atten, pad_out;
    uint16_t dac;
} level_regs;

static level_regs read_level_regs(void)
{
    level_regs r = {m.io[REG_ATTEN - IO_BASE], (uint8_t)(m.io[REG_SYNTH_DATA - IO_BASE] >> 7), level_dac()};

    return r;
}

static int same_regs(level_regs a, level_regs b)
{
    return a.atten == b.atten && a.pad_out == b.pad_out && a.dac == b.dac;
}

/* A typed level (no hysteresis) at a generator frequency in 10 Hz. */
static level_regs level_at(int32_t freq_10hz, int16_t tenths_dbm, uint8_t bnc)
{
    synth_set_frequency(freq_10hz);
    level_entered();
    level_set(tenths_dbm, bnc);
    return read_level_regs();
}

/* What the level registers are without any correction, from the level table: calibration data of zero,
 * attenuation in 0.01 dB. Interpolated between entries, rounded to the 10 bit DAC. */
static level_regs expected_regs(int32_t fine, uint8_t bnc)
{
    static const uint8_t pattern[] = {0x00, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0xC0, 0xD0, 0xE0, 0xF0, 0xF0};
    int step = (int)(fine / 1000), position = (int)(fine % 1000 / 10), hundredths = (int)(fine % 10);
    level_regs r;

    if (step == 12) {
        position = 100;
        hundredths = 0;
    }
    int dac = level_table[position] * 4;
    if (hundredths) {
        int counts = (level_table[position + 1] - level_table[position]) * 4 * hundredths;
        dac += counts >= 0 ? (counts + 5) / 10 : (counts - 5) / 10;
    }
    r.atten = (uint8_t)((pattern[step] & 0xE0u) | (bnc ? 0x10u : 0u) | (m.io[REG_ATTEN - IO_BASE] & 0x0Fu));
    r.pad_out = !(pattern[step] & 0x10u);
    r.dac = (uint16_t)(dac << 6);
    return r;
}

static void erase_response_table(void)
{
    memset(store, 0xFF, sizeof store);
    response_load();
}

/* A table written over GPIB: 1 MHz +1.00 dB, 25 MHz -1.20 dB, 100 MHz -0.50 dB. Invented values. */
static void write_test_table(void)
{
    gpib_send_line("FNFA1000,100,25000,-120,100000,-50FW3");
}

static void test_response_none(void)
{
    uint8_t calibration[0x17];
    int differ = 0;

    memcpy(calibration, &m.eeprom[0x700], sizeof calibration);
    memset(&m.eeprom[0x700], 0, sizeof calibration);
    erase_response_table();
    check_value(response_status(), RESPONSE_NONE, "no table: state");
    check_value(response_correction(2500000), 0, "no table: no correction at 25 MHz");
    for (int tenths = 0; tenths <= 1200; tenths += 3)
        for (int f = 0; f < 4; f++) {
            static const int32_t freqs[] = {40000, 2000000, 30000000, 100000000};
            level_regs got = level_at(freqs[f], (int16_t)(-tenths), 1), want = expected_regs(tenths * 10, 1);

            differ += !same_regs(got, want);
        }
    check_value(differ, 0, "no table: every level as from the level table");
    gpib_send_line("HP");
    check_row(31, "FREQ RESPONSE CORR: NO TABLE", "HELP: no table");
    gpib_send_line("XG");
    memcpy(&m.eeprom[0x700], calibration, sizeof calibration);
    app_init();
}

static void test_response_table(void)
{
    uint8_t calibration[0x17], store_disable = m.eeprom[PARAM_STORE_DISABLE - 0xF000u];
    char line[80];
    int differ = 0, out_of_table = 0;

    memcpy(calibration, &m.eeprom[0x700], sizeof calibration);
    memset(&m.eeprom[0x700], 0, sizeof calibration);
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = 0;
    erase_response_table();
    app_init();
    poll_all();
    machine_gpib_set_remote(&m, true);

    /* GPIB: written, read back. */
    int writes = store_writes;
    write_test_table();
    check_value(store_writes - writes, 1, "FW: one write of the store");
    check_value(machine_gpib_serial_poll(&m) & RESPONSE_ERROR_BITS, 0, "FW: no error");
    check_value(response_status(), RESPONSE_ACTIVE, "FW: active");
    gpib_send_line("FQ");
    gpib_read_line(line, sizeof line);
    char expected[80];
    snprintf(expected, sizeof expected, "ACTIVE,3,%08X,%08X", response_fingerprint(), response_fingerprint());
    check_text(line, expected, "FQ");
    gpib_send_line("FQ2");
    gpib_read_line(line, sizeof line);
    check_text(line, "25000,-120", "FQ2");
    gpib_send_line("FQ4");
    check_value(machine_gpib_serial_poll(&m) & RESPONSE_ERROR_BITS, 0x28, "FQ4 of 3 points: data error");

    /* Interpolated, none outside the table, none at 300 MHz. */
    check_value(response_correction(100000), 100, "1 MHz");
    check_value(response_correction(1300000), -10, "13 MHz, interpolated");
    check_value(response_correction(2500000), -120, "25 MHz");
    check_value(response_correction(6250000), -85, "62.5 MHz, interpolated");
    check_value(response_correction(10000000), -50, "100 MHz, the last point");
    check_value(response_correction(10000001), 0, "just above the last point: none");
    check_value(response_correction(99999), 0, "just below the first point: none");
    check_value(response_correction(30000000), 0, "300 MHz: none");

    /* The level moves as a change of the attenuation by the correction would. */
    for (int tenths = 0; tenths <= 1200; tenths += 3) {
        static const struct { int32_t freq; int correction; } at[] = {
            {100000, 100}, {1300000, -10}, {2500000, -120}, {6250000, -85}, {30000000, 0}, {50000000, 0}};

        for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) {
            uint8_t bnc = (uint8_t)(tenths & 1);
            int attenuation = tenths - (bnc ? 0 : 200); /* the N socket's pad */
            int32_t fine = (attenuation < 0 ? 0 : attenuation) * 10 - at[i].correction;
            level_regs got = level_at(at[i].freq, (int16_t)(-tenths), bnc);

            if (fine < 0)
                fine = 0;
            if (fine > 12000)
                fine = 12000;
            differ += !same_regs(got, expected_regs(fine, bnc));
            out_of_table += got.dac > (uint16_t)(level_table[0] << 8) || got.dac < (uint16_t)(level_table[LEVEL_TABLE_SIZE - 1] << 8);
        }
    }
    check_value(differ, 0, "with a table: each level as the attenuation less the correction");
    check_value(out_of_table, 0, "with a table: the DAC stays within its table");

    /* The ends of the range: the DAC goes no further than without a correction. */
    check_value(same_regs(level_at(100000, 0, 1), expected_regs(0, 1)), 1, "+1 dB at the highest level: stays there");
    check_value(same_regs(level_at(2500000, -1200, 1), expected_regs(12000, 1)), 1, "-1.2 dB at the lowest level: stays there");

    /* A step boundary moves with the correction, without a jump: 25 MHz, -1.20 dB, typed levels 0.1 dB apart
     * around the boundary at 30 dB. Each one lies 0.1 dB from the one before, as without a correction. */
    for (int tenths = 270; tenths <= 300; tenths++) {
        level_regs got = level_at(2500000, (int16_t)(-tenths), 1), uncorrected = level_at(30000000, (int16_t)(-tenths - 12), 1);

        snprintf(expected, sizeof expected, "step boundary, %d.%d dB at 25 MHz", tenths / 10, tenths % 10);
        check_value(same_regs(got, uncorrected), 1, expected);
    }

    /* The same pads, waits and order as an uncorrected change to the same registers. */
    level_at(30000000, -455, 0);
    char uncorrected_steps[sizeof level_steps];
    CAPTURE_LEVEL(level_at(30000000, -612, 1));
    snprintf(uncorrected_steps, sizeof uncorrected_steps, "%s", level_steps);
    level_at(2500000, -443, 0); /* = -45.5 dBm uncorrected */
    CAPTURE_LEVEL(synth_set_frequency(2500000); level_entered(); level_set(-600, 1));
    check_text(level_steps, uncorrected_steps, "with a correction: pads, waits and order as without");

    /* A new frequency sets the level again, with the correction there. */
    level_at(30000000, -500, 0);
    level_regs before = read_level_regs();
    synth_set_frequency(2500000);
    check_value(same_regs(read_level_regs(), expected_regs(3120, 0)), 1, "to 25 MHz: the level follows");
    synth_set_frequency(30000000);
    check_value(same_regs(read_level_regs(), before), 1, "back to 300 MHz: as before");

    /* The self test's level too, and it follows the frequency and the table. */
    level_set_self_test(20);
    check_value(same_regs(read_level_regs(), expected_regs(200, 0)), 1, "self test, 2 dB at 300 MHz: no correction");
    synth_set_frequency(2500000);
    check_value(same_regs(read_level_regs(), expected_regs(320, 0)), 1, "self test, to 25 MHz: the level follows");
    level_set_self_test(50);
    check_value(same_regs(read_level_regs(), expected_regs(620, 0)), 1, "self test, 5 dB at 25 MHz: corrected");
    gpib_send_line("FO0");
    check_value(same_regs(read_level_regs(), expected_regs(500, 0)), 1, "self test, FO0: no correction");
    gpib_send_line("FO1");
    check_value(same_regs(read_level_regs(), expected_regs(620, 0)), 1, "self test, FO1: corrected again");

    /* Over the keys too, at both sockets. */
    gpib_send_line("RGFR25MZLV-50DM");
    check_value(same_regs(read_level_regs(), expected_regs(3120, 0)) || same_regs(read_level_regs(), expected_regs(5120, 1)), 1,
                "GPIB at 25 MHz, -50 dBm");

    /* FO0 switches it off until power-on, FO1 on again. */
    gpib_send_line("FO0");
    check_value(response_status(), RESPONSE_OFF, "FO0: off");
    check_value(response_correction(2500000), 0, "FO0: no correction");
    level_regs off = read_level_regs();
    gpib_send_line("FO1");
    check_value(same_regs(read_level_regs(), off), 0, "FO1: the level moves again");
    check_value(response_status(), RESPONSE_ACTIVE, "FO1: active");

    /* HELP shows the state. */
    gpib_send_line("HP");
    check_row(31, "FREQ RESPONSE CORR: ACTIVE", "HELP: active");
    gpib_send_line("XG");
    check_value(help_active(), 0, "HELP closed");

    /* Another instrument: other calibration data from F717 on. Bytes of the user's own there do not count. */
    uint8_t saved = m.eeprom[0x7A8];
    m.eeprom[0x7A8] ^= 1; /* an accessory switched */
    response_load();
    check_value(response_status(), RESPONSE_ACTIVE, "an accessory switched: still this instrument");
    m.eeprom[0x7A8] = saved;
    saved = m.eeprom[0x717];
    m.eeprom[0x717] ^= 1;
    response_load();
    check_value(response_status(), RESPONSE_OTHER_INSTRUMENT, "other AM tracking data: another instrument");
    check_value(response_correction(2500000), 0, "another instrument: no correction");
    check_value(same_regs(level_at(2500000, -500, 0), expected_regs(3000, 0)), 1, "another instrument: level as without");
    gpib_send_line("FQ");
    gpib_read_line(line, sizeof line);
    check_value(!strncmp(line, "OTHER INSTRUMENT,3,", 19), 1, "FQ: another instrument");
    gpib_send_line("FQ3");
    gpib_read_line(line, sizeof line);
    check_text(line, "100000,-50", "FQ3 of the table of another instrument, for a backup");
    gpib_send_line("HP");
    check_row(31, "FREQ RESPONSE CORR: OTHER INSTRUMENT", "HELP: another instrument");
    gpib_send_line("XG");
    m.eeprom[0x717] = saved;
    response_load();
    check_value(response_status(), RESPONSE_ACTIVE, "this instrument again");

    /* A damaged table. */
    store[20] ^= 0x40;
    response_load();
    check_value(response_status(), RESPONSE_BAD_CRC, "a byte changed: bad CRC");
    check_value(response_correction(2500000), 0, "bad CRC: no correction");
    store[20] ^= 0x40;
    response_load();
    check_value(response_status(), RESPONSE_ACTIVE, "the byte back: active");
    store[4] = 2; /* a later format */
    response_load();
    check_value(response_status(), RESPONSE_INVALID, "another version: invalid");
    store[4] = 1;

    /* Writing is refused when the table is wrong, and then nothing is written. */
    writes = store_writes;
    gpib_send_line("FNFA1000,100,25000,-120FW3");
    check_value(machine_gpib_serial_poll(&m) & RESPONSE_ERROR_BITS, 0x28, "FW3 of 2 points: data error");
    gpib_send_line("FNFA25000,100,1000,-120FW2");
    check_value(machine_gpib_serial_poll(&m) & RESPONSE_ERROR_BITS, 0x28, "points out of order: data error");
    gpib_send_line("FW2");
    gpib_send_line("FNFA1000,2001,25000,0FW2");
    gpib_send_line("FNFA1000FW1");
    gpib_send_line("FNFA1000,100,25000FW1");
    gpib_send_line("FNFA1000,100FW1");
    check_value(store_writes - writes, 0, "wrong tables: nothing written");
    response_load();
    check_value(response_status(), RESPONSE_ACTIVE, "wrong tables: the old one stays");
    gpib_send_line("PG");
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = 1;
    write_test_table();
    gpib_send_line("FE");
    check_value(store_writes - writes, 0, "memory writes blocked: nothing written");
    check_value(machine_gpib_serial_poll(&m) & RESPONSE_ERROR_BITS, 0x28, "memory writes blocked: data error");
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = 0;
    gpib_send_line("PG");
    store_write_fails = 1;
    write_test_table();
    check_value(machine_gpib_serial_poll(&m) & RESPONSE_ERROR_BITS, 0x24, "the flash fails: abnormal operation");

    /* FE erases it, and the level is as without. */
    write_test_table();
    gpib_send_line("FE");
    check_value(response_status(), RESPONSE_NONE, "FE: no table");
    check_value(store[0] == 0xFF && store[100] == 0xFF, 1, "FE: the store erased");
    check_value(same_regs(level_at(2500000, -500, 0), expected_regs(3000, 0)), 1, "FE: level as without");
    gpib_send_line("FQ");
    gpib_read_line(line, sizeof line);
    snprintf(expected, sizeof expected, "NO TABLE,0,00000000,%08X", response_fingerprint());
    check_text(line, expected, "FQ without a table");

    machine_gpib_set_remote(&m, false);
    erase_response_table();
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = store_disable;
    memcpy(&m.eeprom[0x700], calibration, sizeof calibration);
    app_init();
    poll_all();
}

/* A line typed at the controller, and the time the instrument takes for it. */
static void rt_gpib(const char *text)
{
    gpib_send_line(text);
    run_us(300000);
}

/* At the front panel, as HELP in remote only returns to local. */
static void toggle_pd_emf(void)
{
    machine_gpib_set_remote(&m, false);
    run_us(10000);
    rt_key(KEY_HELP);
    rt_key(KEY_BAR_CHART);
    rt_key(KEY_RX);
}

static void close_parameters(void)
{
    rt_key(KEY_HOLD_DISPLAY);
    rt_key(KEY_HOLD_DISPLAY);
    run_us(300000);
    machine_gpib_set_remote(&m, true);
}

/* The level at the BNC socket, 20 dB less at the N socket, and the voltage on the screen. */
static void check_level(double dbm, const char *shown, const char *what)
{
    check_near(rt_state().generator_dbm, dbm, 0.6, what);
    if (shown)
        check_value(screen_has(shown), 1, what);
}

/* 10 mV are 6 dB less as EMF than as PD. The front panel's key changed the text only, and a test that waited, or
 * had the generator parked, kept its level. The levels are those of the original. */
static void test_level_after_pd_emf(void)
{
    static const char *const parked[] = {"TX", "AG"};

    power_on_realtime(1);
    machine_gpib_set_remote(&m, true);
    rt_gpib("DX");
    rt_gpib("RGLV1MV");
    check_level(-47.0, "1.000mV", "1 mV PD, DUPLEX");
    rt_gpib("RX");
    rt_gpib("RGLV10MV");
    check_level(-7.0, "10.00mV  PD", "10 mV PD");
    toggle_pd_emf();
    check_level(-7.0, NULL, "PD/EMF in the menu: the level waits until it closes");
    close_parameters();
    check_level(-13.0, "10.00mV  EMF", "10 mV EMF, by key");
    rt_gpib("DX");
    check_level(-53.0, "1.000mV", "PD/EMF by key, the level of DUPLEX that waited");
    rt_gpib("PD");
    check_level(-47.0, "1.000mV", "PD over GPIB in DUPLEX");
    rt_gpib("RX");
    check_level(-7.0, "10.00mV  PD", "PD in DUPLEX, the level of RX that waited");

    /* The generator stays parked. In AUDIO TEST it came on. */
    for (size_t i = 0; i < sizeof parked / sizeof parked[0]; i++) {
        rt_gpib(parked[i]);
        check_value(rt_state().generator_dbm < -95.0, 1, "generator parked");
        rt_gpib(i ? "PD" : "EM");
        check_value(rt_state().generator_dbm < -95.0, 1, "generator parked after PD or EM");
        rt_gpib("RX");
        check_level(i ? -7.0 : -13.0, i ? "10.00mV  PD" : "10.00mV  EMF", "PD or EM with the generator parked, then RX");
    }

    /* An open menu keeps the screen, and the level waits as with the key. */
    rt_gpib("HP");
    rt_gpib("EM");
    check_row(0, "HELP", "EM while HELP is open: the menu stays");
    check_level(-7.0, NULL, "EM while HELP is open");
    rt_gpib("XG"); /* return */
    check_level(-13.0, "10.00mV  EMF", "EM while HELP was open, after it");

    /* -21 dBm as EMF are 6 dB more as PD: above the range, so 20 dB less. */
    rt_gpib("RGLV40MV");
    check_level(-1.0, "40.00mV  EMF", "40 mV EMF");
    toggle_pd_emf();
    rt_key(KEY_RX);
    close_parameters();
    check_level(-1.0, "40.00mV  EMF", "PD/EMF twice in the menu changes nothing");
    rt_gpib("PD");
    check_level(-15.0, "4.000mV  PD", "a level above the range as PD moves by 20 dB");
    rt_gpib("RGLV.025UV");
    check_level(-119.0, "0.025uV  PD", "25 nV PD");
    toggle_pd_emf();
    close_parameters();
    check_level(-105.0, "0.250uV  EMF", "a level below the range as EMF moves by 20 dB");
    rt_gpib("RGLV-30DM");
    rt_gpib("PD");
    check_level(-10.0, "-30.0dBm", "a level in dBm stays");
    end_realtime();
}

/* AF VOLTS in DUPLEX without a second measurement: after a step of the level a part of the readings, or all, had the
 * range of another conversion, so that 3 V came as 0.6, 1.2 or 2.55 V for good. */
static void test_duplex_volts_after_steps(void)
{
    static const double steps[][2] = {{0.5, 3.0}, {8.0, 0.5}, {1.0, 15.0}, {0.02, 8.0}};

    for (int off = 0; off < 2; off++)
        for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
            char what[100];
            int wrong = 0;

            power_on_realtime((uint32_t)i + 1u);
            machine_set_rf_input(&m, 145500000u, 20.0, false);
            machine_set_af_input(&m, steps[i][0], 1000.0, 30.0);
            rt_key(KEY_DUPLEX);
            if (off) {
                rt_key(KEY_MOD_ON_OFF);
            } else {
                rt_key(KEY_DISTORTION);
                rt_key(KEY_DISTORTION); /* dBV */
            }
            run_us(3000000 + 57000u * i);
            machine_set_af_input(&m, steps[i][1], 1000.0, 30.0);
            run_us(3000000); /* one range in each turn, up to six of them */
            for (int k = 0; k < 60; k++) {
                run_us(50000);
                double volts = reading_value(READING_AF_LEVEL);
                wrong += volts < steps[i][1] * 0.97 || volts > steps[i][1] * 1.03;
            }
            snprintf(what, sizeof what, "DUPLEX, %s: wrong readings of 60 after %g V to %g V",
                     off ? "modulation off" : "dBV", steps[i][0], steps[i][1]);
            check_value(wrong, 0, what);
        }
    end_realtime();
}

/* Filter and coupling on the screen and as switched: E03B bits 3-2, E03E bit 2. */
static void check_af_input(const char *filter, uint8_t switched, const char *coupling, const char *what)
{
    check_text(readings_get(READING_FILTER), filter, what);
    check_value(LAST_REG(REG_AF_FILTER) & 0x0Cu, switched, what);
    check_value(LAST_REG(REG_RANGE_E3E) & 0x04u, strcmp(coupling, "AC") ? 0x00 : 0x04, what);
    check_value(screen_has(coupling), 1, what);
}

/* STORE or RECALL of slot 0n. */
static void rt_slot(uint8_t key, uint8_t digit)
{
    rt_key(key);
    rt_key(KEY_0);
    rt_key(digit);
    run_us(500000);
}

/* After another test the screen showed the filter and the coupling chosen before, while the band pass and AC were
 * switched on. Each test has its own, as in the original, where SINAD and DIST'N start with those two. */
static void test_af_input_of_each_test(void)
{
    power_on_realtime(1);
    rt_key(KEY_AF_LOW_PASS);
    check_af_input("50kHz LP", 0x00, "AC", "RX, SINAD with the wide filter");
    rt_key(KEY_HELP);
    rt_key(KEY_HOLD_DISPLAY);
    check_af_input("50kHz LP", 0x00, "AC", "RX, SINAD with the wide filter after HELP");
    rt_key(KEY_TX);
    rt_key(KEY_RX);
    check_af_input("0.3-3.4kHz", 0x04, "AC", "RX after TX, SINAD");

    rt_key(KEY_DISTORTION);
    rt_key(KEY_DISTORTION); /* dBV */
    rt_key(KEY_AC_DC);
    check_af_input("50kHz LP", 0x00, "DC", "RX, dBV with DC");
    rt_key(KEY_TX);
    rt_key(KEY_RX);
    check_af_input("50kHz LP", 0x00, "DC", "RX after TX, dBV with DC");
    rt_key(KEY_DUPLEX);
    check_af_input("0.3-3.4kHz", 0x04, "AC", "DUPLEX has its own");
    rt_key(KEY_AC_DC);
    rt_key(KEY_AF_LOW_PASS_300);
    check_af_input("300Hz LP", 0x08, "DC", "DUPLEX, dBV with DC");
    rt_key(KEY_RX);
    check_af_input("50kHz LP", 0x00, "DC", "RX after DUPLEX");
    rt_key(KEY_AF_GEN);
    check_af_input("0.3-3.4kHz", 0x04, "AC", "AUDIO TEST has its own");
    rt_key(KEY_AC_DC);
    rt_key(KEY_AF_LOW_PASS_300);
    rt_key(KEY_RX);
    check_af_input("50kHz LP", 0x00, "DC", "RX after AUDIO TEST");
    rt_key(KEY_AF_GEN);
    check_af_input("300Hz LP", 0x08, "DC", "AUDIO TEST again");
    rt_key(KEY_DUPLEX);
    check_af_input("300Hz LP", 0x08, "DC", "DUPLEX again, from AUDIO TEST");

    /* The second reading is common to RX and DUPLEX: SINAD needs AC there too. */
    rt_key(KEY_SINAD_SN);
    check_af_input("0.3-3.4kHz", 0x04, "AC", "DUPLEX, SINAD");
    rt_key(KEY_RX);
    check_af_input("0.3-3.4kHz", 0x04, "AC", "RX after SINAD in DUPLEX");

    rt_key(KEY_DISTORTION);
    rt_key(KEY_DISTORTION);
    rt_key(KEY_AC_DC);
    start_selftest();
    run_us(3000000);
    for (int i = 0; i < 4 && (selftest_active() || help_active()); i++)
        rt_key(KEY_HOLD_DISPLAY);
    check_af_input("50kHz LP", 0x00, "DC", "RX after a self test");

    /* A slot of AUDIO TEST holds its filter, coupling and DIST'N, and not those of the transmitter test. */
    rt_key(KEY_TX);
    rt_key(KEY_DISTORTION);
    rt_key(KEY_AF_LOW_PASS);
    rt_key(KEY_RX);
    rt_key(KEY_AF_GEN);
    rt_slot(KEY_STORE, KEY_5);
    rt_key(KEY_DISTORTION);
    rt_slot(KEY_STORE, KEY_6);
    rt_key(KEY_TX);
    rt_key(KEY_DISTORTION); /* off */
    rt_key(KEY_RX);
    rt_slot(KEY_RECALL, KEY_5);
    check_af_input("300Hz LP", 0x08, "DC", "RECALL of AUDIO TEST with dBV");
    check_value(app_distortion_on(), 0, "RECALL of AUDIO TEST with dBV: DIST'N");
    rt_slot(KEY_RECALL, KEY_6);
    check_af_input("0.3-3.4kHz", 0x04, "AC", "RECALL of AUDIO TEST with DIST'N");
    check_value(app_distortion_on(), 1, "RECALL of AUDIO TEST with DIST'N: DIST'N");
    rt_key(KEY_TX);
    check_text(readings_get(READING_FILTER), "15kHz LP", "TX after RECALL of AUDIO TEST: filter");
    check_value(app_distortion_on(), 0, "TX after RECALL of AUDIO TEST: DIST'N");
    end_realtime();
}

/* MOD FREQ in DUPLEX is the transmitter's. The counter has the receiver's tone for half of the time, and showed that
 * one: 1 kHz for a transmitter with 400 Hz or without modulation. */
static void test_duplex_mod_freq(void)
{
    /* At some levels the trigger gain stays at the switch: the last period of the receiver's tone looks good then. */
    static const struct {
        double hz, volts;
    } cases[] = {{100.0, 0.5}, {400.0, 8.0}, {1000.0, 0.5}, {3000.0, 8.0}, {0.0, 8.0}, {0.0, 2.0}, {0.0, 0.5}};
    char held[20];

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        double tone = cases[i].hz;
        char what[80];
        int wrong = 0;

        power_on_realtime((uint32_t)i + 1u);
        machine_set_rf_input(&m, 145500000u, 20.0, false);
        machine_set_af_input(&m, cases[i].volts, 1000.0, 30.0);
        machine_set_rf_modulation(&m, tone > 0.0 ? 3.0 : 0.0, tone > 0.0 ? tone : 1000.0);
        rt_key(KEY_DUPLEX);
        run_us(4000000);
        for (int k = 0; k < 100; k++) {
            run_us(50000);
            double hz = reading_value(READING_MOD_FREQ);
            wrong += hz < tone * 0.995 || hz > tone * 1.005;
        }
        snprintf(what, sizeof what, "DUPLEX: wrong MOD FREQ of 100, %g Hz beside %g V", tone, cases[i].volts);
        check_value(wrong, 0, what);
    }

    machine_set_rf_modulation(&m, 3.0, 400.0);
    run_us(2000000);
    check_near(reading_value(READING_MOD_FREQ), 400.0, 1.0, "DUPLEX: MOD FREQ before HOLD");
    rt_key(KEY_HOLD_DISPLAY);
    snprintf(held, sizeof held, "%s", readings_get(READING_MOD_FREQ));
    machine_set_rf_modulation(&m, 3.0, 700.0);
    run_us(2000000);
    check_text(readings_get(READING_MOD_FREQ), held, "DUPLEX: MOD FREQ during HOLD");
    rt_key(KEY_HOLD_DISPLAY);
    run_us(2000000);
    check_near(reading_value(READING_MOD_FREQ), 700.0, 1.0, "DUPLEX: MOD FREQ after HOLD");
    end_realtime();
}

/* The modulation switch of DUPLEX stopped SINAD in RX, and the other way round, and that of either stopped DIST'N in
 * AUDIO TEST. */
static void test_modulation_switch_of_each_test(void)
{
    power_on_realtime(1);
    machine_set_rf_input(&m, 145500000u, 20.0, false);
    machine_set_af_input(&m, 0.5, 1000.0, 20.0);
    run_us(3000000);
    rt_key(KEY_DUPLEX);
    rt_key(KEY_MOD_ON_OFF);
    run_us(3000000);
    check_text(readings_get(READING_RX_SECOND), "", "DUPLEX, modulation off: no SINAD");
    rt_key(KEY_RX);
    run_us(3000000);
    check_near(reading_value(READING_RX_SECOND), 20.0, 0.3, "RX after DUPLEX with the modulation off: SINAD");
    rt_key(KEY_MOD_ON_OFF);
    rt_key(KEY_DUPLEX);
    rt_key(KEY_MOD_ON_OFF);
    run_us(5000000);
    check_near(reading_value(READING_RX_SECOND), 20.0, 0.3, "DUPLEX after RX with the modulation off: SINAD");
    rt_key(KEY_RX);
    run_us(3000000);
    check_text(readings_get(READING_RX_SECOND), "", "RX, modulation still off: no SINAD");
    rt_key(KEY_AF_GEN);
    rt_key(KEY_DISTORTION);
    run_us(3000000);
    check_near(reading_value(READING_RX_SECOND), 10.0, 0.3, "AUDIO TEST after RX with the modulation off: DIST'N");
    end_realtime();
}

/* RECALL of an AUDIO TEST with a typed transmitter frequency notes that frequency only. DUPLEX took the measuring
 * receiver for tuned to it, and measured nothing of a transmitter there. */
static void test_duplex_after_recall(void)
{
    power_on_realtime(1);
    machine_set_rf_input(&m, 145500000u, 20.0, false);
    machine_set_rf_modulation(&m, 3.0, 1000.0);
    rt_key(KEY_TX);
    const uint8_t keys[] = {KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_POINT, KEY_5, KEY_MHZ, KEY_RX, KEY_AF_GEN,
                            KEY_STORE, KEY_0, KEY_5, KEY_RX, KEY_TX, KEY_FREQ, KEY_4, KEY_3, KEY_3, KEY_MHZ,
                            KEY_RX, KEY_RECALL, KEY_0, KEY_5};
    for (size_t i = 0; i < sizeof keys; i++)
        rt_key(keys[i]);
    run_us(500000);
    check_row(0, "AUDIO TEST", "RECALL of an audio test");
    rt_key(KEY_DUPLEX);
    run_us(5000000);
    check_value(rt_state().receiver_tuned, 1, "DUPLEX after RECALL: receiver tuned");
    check_near(reading_value(READING_POWER), 0.02, 0.0005, "DUPLEX after RECALL: power");
    check_near(reading_value(READING_MOD_LEVEL), 3000.0, 60.0, "DUPLEX after RECALL: deviation");
    end_realtime();
}

/* The measuring receiver follows a transmitter once two readings of the RF counter agree, and a test begins with the
 * coarse gate. It waited for three readings, and at a resolution of 1 Hz each of them took a second if the test before
 * had left the fine gate. RX=TX FREQ then knows the transmitter from DUPLEX alone. */
static void test_duplex_follows_soon(void)
{
    power_on_realtime(1);
    m.eeprom[PARAM_COUNTER_FINE - 0xF000u] = 1;
    machine_set_rf_input(&m, 145500000u, 1000.0, false);
    machine_set_rf_modulation(&m, 3.0, 1000.0);
    rt_key(KEY_DUPLEX);
    run_us(1700000);
    check_value(rt_state().receiver_set, 1, "DUPLEX: receiver tuned after two readings");
    run_us(2000000);
    check_near(reading_value(READING_POWER), 1.0, 0.03, "DUPLEX: power of a transmitter it had to find");
    rt_key(KEY_RX);
    rt_key(KEY_RX_EQUALS_TX);
    run_us(200000);
    check_value(screen_has("145.50000MHz"), 1, "RX=TX FREQ after DUPLEX, with no transmitter test before");

    machine_set_rf_input(&m, 100000000u, 1000.0, false);
    rt_key(KEY_TX);
    run_us(5000000);
    check_value(rt_state().receiver_tuned, 1, "transmitter test at 100 MHz: receiver tuned");
    rt_key(KEY_RX);
    machine_set_rf_input(&m, 145500000u, 1000.0, false);
    rt_key(KEY_DUPLEX);
    run_us(1700000);
    check_value(rt_state().receiver_set, 1, "DUPLEX after a transmitter test at 100 MHz: receiver tuned");
    end_realtime();
}

/* DUPLEX begins with the 20 dB pad in front of the counter. An instrument counted 20 mW at 145.5 MHz behind it as 210.2
 * to 210.4 MHz, each time another value, until the pad was out. Such readings are not shown. The input itself
 * changes here, as the model's counter gives twice the frequency, always the same, with too little signal. */
static void test_duplex_first_frequency(void)
{
    static const uint32_t wrong_hz[] = {210344870u, 210261000u, 210318160u, 210233560u, 210329980u, 210253550u};
    unsigned shown = 0;

    power_on_realtime(1);
    m.eeprom[PARAM_COUNTER_FINE - 0xF000u] = 1;
    machine_set_rf_input(&m, wrong_hz[0], 1000.0, false);
    rt_key(KEY_DUPLEX);
    for (unsigned i = 0; i < 11; i++) { /* 1.1 s: two readings, the third begins */
        machine_set_rf_input(&m, wrong_hz[i % 6u], 1000.0, false);
        run_us(100000);
        shown += readings_get(READING_RF_COUNTER)[0] != 0;
    }
    check_value(shown, 0, "DUPLEX: frequencies shown that no second reading agrees with");
    machine_set_rf_input(&m, 145500000u, 1000.0, false);
    run_us(1700000);
    check_near(reading_value(READING_RF_COUNTER), 145500000.0, 100.0, "DUPLEX: the right frequency after them");

    /* From then on every reading is shown, as before. */
    machine_set_rf_input(&m, 145600000u, 1000.0, false);
    run_us(1000000);
    check_near(reading_value(READING_RF_COUNTER), 145550000.0, 51000.0, "DUPLEX: a transmitter that moves later");
    end_realtime();

    /* A transmitter that never gives two readings alike appears with the third. */
    power_on_realtime(1);
    rt_key(KEY_DUPLEX);
    for (unsigned i = 0; i < 25; i++) {
        machine_set_rf_input(&m, wrong_hz[i % 6u] + i * 30011u, 1000.0, false);
        run_us(100000);
    }
    check_value(readings_get(READING_RF_COUNTER)[0] != 0, 1, "DUPLEX: an unsteady transmitter appears too");
    end_realtime();

    /* The transmitter that the receiver is already on appears with the first reading. */
    power_on_realtime(1);
    m.eeprom[PARAM_COUNTER_FINE - 0xF000u] = 1;
    machine_set_rf_input(&m, 145500000u, 1000.0, false);
    rt_key(KEY_TX);
    run_us(5000000);
    rt_key(KEY_RX);
    rt_key(KEY_DUPLEX);
    run_us(1100000);
    check_near(reading_value(READING_RF_COUNTER), 145500000.0, 100.0, "DUPLEX: the transmitter of the test before");
    end_realtime();
}

/* The RF counter is a custom chip without a data sheet: its digits and its clear pulse get the time the original gives
 * them, and so does the strobe of the receiver's tuning. */
static void test_rf_counter_lines(void)
{
    power_on_realtime(1);
    machine_set_rf_input(&m, 145500000u, 1000.0, false);
    digit_us_min = clear_us_min = strobe_us_min = 1000000u;
    digits_read = strobes = 0;
    watch_rf_lines = 1;
    rt_key(KEY_TX);
    run_us(4000000);
    watch_rf_lines = 0;
    check_value(digits_read >= 9u && strobes >= 8u, 1, "the RF counter was read and the receiver tuned");
    check_value(digit_us_min >= 83u, 1, "RF counter: a digit is read 83 us after its number");
    check_value(clear_us_min >= 83u, 1, "RF counter: clear pulse of 83 us");
    check_value(strobe_us_min >= 106u, 1, "receiver: tuning strobe of 106 us");
    if (digit_us_min < 83u || clear_us_min < 83u || strobe_us_min < 106u)
        printf("  shortest: %u, %u, %u us\n", digit_us_min, clear_us_min, strobe_us_min);
    end_realtime();
}

/* IPn over GPIB has the numbers of the original: 0 BNC, 1 N; in DUPLEX 1 two port, 2 one port. The other number
 * changes nothing. */
static void test_gpib_input_select(void)
{
    static const char *const tests[] = {"RX", "TX"};

    app_init();
    for (unsigned i = 0; i < 2; i++) {
        gpib_send_line(tests[i]);
        gpib_send_line("IP1");
        check_value(app_input_select(), 1, "IP1: N socket");
        gpib_send_line("IP2");
        check_value(app_input_select(), 1, "IP2 outside DUPLEX changes nothing");
        gpib_send_line("IP0");
        check_value(app_input_select(), 0, "IP0: BNC socket");
        gpib_send_line("IP2");
        check_value(app_input_select(), 0, "IP2 outside DUPLEX changes nothing, from BNC");
    }
    gpib_send_line("DX");
    gpib_send_line("IP2");
    check_row_has(15, "one port", 1, "DUPLEX, IP2: one port");
    gpib_send_line("IP0");
    check_row_has(15, "one port", 1, "DUPLEX, IP0 changes nothing");
    gpib_send_line("IP1");
    check_row_has(15, "two port", 1, "DUPLEX, IP1: two port");
    gpib_send_line("IP1");
    check_row_has(15, "two port", 1, "DUPLEX, IP1 again");
    app_init();
}

/* S/N switches the modulation off and on again. While calling tones repeat, that put 1 kHz in the place of tones. */
static void test_sn_beside_calling_tones(void)
{
    static const double ccir[] = {1124.0, 1197.0, 1275.0, 1358.0, 1446.0};
    static const uint8_t numbers[] = {KEY_1, KEY_2, KEY_3, KEY_4, KEY_5};
    int wrong = 0;

    power_on_realtime(1);
    machine_set_af_receiver(&m, 0.5, 20.0);
    rt_key(KEY_SINAD_SN);
    rt_key(KEY_SINAD_SN); /* S/N */
    run_us(10000000);
    check_near(reading_value(READING_RX_SECOND), 20.0, 0.5, "S/N before calling tones");
    rt_key(KEY_TONES);
    rt_key(KEY_RX); /* CCIR */
    for (size_t i = 0; i < sizeof numbers; i++) {
        rt_key(numbers[i]);
        rt_key(KEY_RX); /* next tone */
    }
    rt_key(KEY_TONES); /* continuous */
    rt_key(KEY_HOLD_DISPLAY); /* return */
    run_us(1000000);
    check_value(screen_has("TS"), 1, "calling tones repeat in the receiver test");
    for (int k = 0; k < 200; k++) {
        machine_state state;
        int known = 0;

        run_us(17000);
        state = rt_state();
        for (size_t i = 0; i < sizeof ccir / sizeof ccir[0]; i++)
            known |= state.generator_tone_hz > ccir[i] - 2.0 && state.generator_tone_hz < ccir[i] + 2.0;
        wrong += state.generator_fm_khz > 0.1 && !known;
    }
    check_value(wrong, 0, "calling tones beside S/N: other tones sent, of 200 looks");
    check_text(readings_get(READING_RX_SECOND), "", "no S/N while calling tones repeat");
    rt_key(KEY_TONES);
    rt_key(KEY_RX);
    rt_key(KEY_TONES); /* stop */
    rt_key(KEY_HOLD_DISPLAY);
    run_us(10000000);
    check_near(reading_value(READING_RX_SECOND), 20.0, 0.5, "S/N after calling tones");
    end_realtime();
}

/* ---- readings after a change ----------------------------------------------------------------- */

/* A reading after a change of test: nothing, or right, and right from by_ms on. */
typedef struct {
    uint8_t reading, row, first_col, last_col; /* and its place on the screen */
    double value, tolerance;
    unsigned by_ms;
} reading_after_change;

#define TX_LEVEL(value, tolerance, by_ms) {READING_MOD_LEVEL, 8, 11, 20, value, tolerance, by_ms}
#define TX_PEAK(value, tolerance, by_ms) {READING_PEAK_POS, 25, 12, 15, value, tolerance, by_ms}
#define TX_FREQ(value, by_ms) {READING_MOD_FREQ, 6, 11, 23, value, 1.0, by_ms}
#define TX_CARRIER(by_ms) {READING_RF_COUNTER, 2, 11, 23, 145.5e6, 30.0, by_ms}
#define RX_VOLTS {READING_AF_LEVEL, 11, 11, 20, 0.5, 0.006, 250}
#define RX_SECOND(value) {READING_RX_SECOND, 13, 11, 19, value, 0.4, 250}
#define RX_FREQ {READING_AF_FREQ, 11, 29, 39, 1000.0, 1.0, 400}
#define DUPLEX_VOLTS {READING_AF_LEVEL, 11, 7, 18, 0.5, 0.006, 250}
#define DUPLEX_SINAD {READING_RX_SECOND, 13, 7, 15, 20.0, 0.4, 250}
#define DUPLEX_LEVEL(value, tolerance, by_ms) {READING_MOD_LEVEL, 9, 28, 39, value, tolerance, by_ms}
#define DUPLEX_PEAK(value, tolerance, by_ms) {READING_COUNT, 25, 25, 28, value, tolerance, by_ms}
#define DUPLEX_FREQ(value, by_ms) {READING_MOD_FREQ, 7, 28, 39, value, 1.0, by_ms}
#define DUPLEX_CARRIER(by_ms) {READING_RF_COUNTER, 3, 27, 39, 145.5e6, 30.0, by_ms}

/* The number in a place of the screen, in its base unit but for the peaks beside the bars, which show none. */
static double number_on_screen(const reading_after_change *place, char *text)
{
    char *unit;
    double value;
    uint8_t length = 0;

    for (uint8_t col = place->first_col; col <= place->last_col; col++) {
        uint8_t c = m.screen[place->row][col];

        text[length++] = c == 41u ? 'k' : (c == 39u ? 'm' : (c >= ' ' && c < 0x7Fu ? (char)c : ' '));
    }
    text[length] = 0;
    value = strtod(text, &unit);
    if (unit == text)
        return -1.0;
    return unit[0] == 'M' ? value * 1e6 : (unit[0] == 'k' ? value * 1e3 : (unit[0] == 'm' ? value * 1e-3 : value));
}

/* What is on the screen and over GPIB after a change of test, from a signal that stays as it is. */
typedef struct {
    const char *name;
    uint8_t before[2], then; /* keys; the first test makes the transmitter known */
    double first_khz, deviation_khz; /* FM during the first test, and from then on. After another one the stay in the
                                      * second test is short, so that the peak detectors still have it */
    reading_after_change readings[4];
} change_case;

static void check_change(const change_case *c, uint32_t seed, double mw, uint8_t one_port, double noise_khz)
{
    enum { SENT_AFTER_MS = 40, SENDING_MS = 3 }; /* the whole screen, and a number: it is sent in parts */
    unsigned right_from[4] = {0}, wrong[4] = {0}, wrong_gpib[4] = {0}, end_ms = 0;
    char first_wrong[4][24], what[96];

    power_on_realtime(seed);
    machine_set_noise(&m, noise_khz);
    machine_set_af_input(&m, 0.5, 1000.0, 20.0);
    machine_set_rf_input(&m, 145500000u, mw, false);
    machine_set_rf_modulation(&m, c->first_khz, 400.0);
    if (one_port) {
        rt_key(KEY_DUPLEX);
        rt_key(KEY_SELECT);
    }
    for (size_t i = 0; i < sizeof c->before; i++) {
        rt_key(c->before[i]);
        run_us(i && c->first_khz != c->deviation_khz ? 500000 : 3000000);
        if (!i)
            machine_set_rf_modulation(&m, c->deviation_khz, 400.0);
    }
    run_us(seed * 23000u); /* another place in the cycle of the measurements */
    for (size_t i = 0; i < 4; i++)
        if (c->readings[i].by_ms + 500u > end_ms)
            end_ms = c->readings[i].by_ms + 500u;
    app_key(c->then);
    run_us(SENT_AFTER_MS * 1000u);
    for (unsigned ms = SENT_AFTER_MS; ms <= end_ms; ms++) {
        run_us(1000);
        for (size_t i = 0; i < 4 && c->readings[i].row; i++) {
            const reading_after_change *r = &c->readings[i];
            char text[24];
            double on_screen = number_on_screen(r, text);
            uint8_t shown = on_screen >= 0.0, bad = shown && fabs(on_screen - r->value) > r->tolerance;

            if (r->reading < READING_COUNT) {
                double value = reading_value(r->reading);

                if (r->reading == READING_PEAK_POS && strchr(readings_get(r->reading), 'k'))
                    value /= 1000.0;
                wrong_gpib[i] += value >= 0.0 && fabs(value - r->value) > r->tolerance;
            }
            if (bad && !wrong[i]++)
                snprintf(first_wrong[i], sizeof first_wrong[i], "%s", text);
            if (bad || !shown)
                right_from[i] = ms + 1u;
        }
    }
    for (size_t i = 0; i < 4 && c->readings[i].row; i++) {
        const reading_after_change *r = &c->readings[i];

        if (wrong[i] > SENDING_MS || wrong_gpib[i]) {
            printf("FAIL: %s, seed %u, row %u: wrong for %u ms, over GPIB for %u ms, '%s' first\n", c->name, (unsigned)seed,
                   r->row, wrong[i], wrong_gpib[i], wrong[i] ? first_wrong[i] : "");
            failures++;
        }
        snprintf(what, sizeof what, "%s, seed %u, row %u: a reading after %u ms", c->name, (unsigned)seed, r->row,
                 right_from[i]);
        check_value(right_from[i] <= r->by_ms + 1u, 1, what);
    }
}

/*
 * For some tenths of a second after a change of test, the readings came from the test before: 6.4 kHz of deviation in
 * the transmitter test from the conversion of the receiver test that was left over, MOD FREQ from AF INPUT, SINAD and AF
 * VOLTS from the notch path. The peak detectors kept them wrong for seconds. Until there is a reading of the new
 * test, its place stays empty now, on the screen and over GPIB. The original shows such numbers for longer, but it
 * leaves the fields of the transmitter test empty at first.
 */
static void test_readings_after_changes(void)
{
    static const change_case cases[] = {
        {"RX to TX", {KEY_TX, KEY_RX}, KEY_TX, 3.0, 3.0,
         {TX_LEVEL(3000.0, 60.0, 500), TX_PEAK(3.0, 0.06, 500), TX_FREQ(400.0, 700), TX_CARRIER(200)}},
        {"RX to TX, no modulation", {KEY_TX, KEY_RX}, KEY_TX, 0.0, 0.0,
         {TX_LEVEL(0.0, 60.0, 600), TX_PEAK(0.0, 0.06, 600), TX_FREQ(0.0, 900)}},
        {"RX to TX, 15 kHz there before", {KEY_TX, KEY_RX}, KEY_TX, 15.0, 1.5,
         {TX_LEVEL(1500.0, 60.0, 3500), TX_PEAK(1.5, 0.06, 3500), TX_FREQ(400.0, 600)}},
        {"RX to TX, no modulation, 15 kHz there before", {KEY_TX, KEY_RX}, KEY_TX, 15.0, 0.0,
         {TX_LEVEL(0.0, 60.0, 5500), TX_PEAK(0.0, 0.06, 5500), TX_FREQ(0.0, 900)}},
        {"RX to DUPLEX, 15 kHz in TX before", {KEY_TX, KEY_RX}, KEY_DUPLEX, 15.0, 1.5,
         {DUPLEX_LEVEL(1500.0, 60.0, 2500), DUPLEX_PEAK(1.5, 0.06, 2500), DUPLEX_FREQ(400.0, 850)}},
        {"DUPLEX to TX", {KEY_TX, KEY_DUPLEX}, KEY_TX, 3.0, 3.0,
         {TX_LEVEL(3000.0, 60.0, 900), TX_PEAK(3.0, 0.06, 900), TX_FREQ(400.0, 600)}},
        {"TX to RX", {KEY_RX, KEY_TX}, KEY_RX, 3.0, 3.0, {RX_VOLTS, RX_SECOND(20.0), RX_FREQ}},
        {"TX to RX, no modulation", {KEY_RX, KEY_TX}, KEY_RX, 0.0, 0.0, {RX_VOLTS, RX_SECOND(20.0), RX_FREQ}},
        {"TX, FM to phase modulation", {KEY_TX, KEY_FM}, KEY_PM, 3.0, 3.0,
         {TX_LEVEL(7.5, 0.15, 400), TX_PEAK(7.5, 0.15, 400), TX_FREQ(400.0, 600)}},
        {"TX, FM to AM", {KEY_TX, KEY_FM}, KEY_AM_PERCENT, 3.0, 3.0,
         {TX_LEVEL(0.0, 3.0, 5500), TX_PEAK(0.0, 3.0, 5500), TX_FREQ(0.0, 900)}},
        {"TX with DIST'N, FM to phase modulation", {KEY_TX, KEY_DISTORTION}, KEY_PM, 3.0, 3.0,
         {{READING_TX_DISTORTION, 10, 11, 19, 24.1, 0.5, 800}, TX_LEVEL(7.5, 0.15, 800)}}, /* 400 Hz pass the notch */
        {"TX, FM pressed again", {KEY_TX, KEY_FM}, KEY_FM, 3.0, 3.0,
         {TX_LEVEL(3000.0, 60.0, 0), TX_PEAK(3.0, 0.06, 0), TX_FREQ(400.0, 0)}},
        {"RX to DUPLEX", {KEY_TX, KEY_RX}, KEY_DUPLEX, 3.0, 3.0,
         {DUPLEX_VOLTS, DUPLEX_SINAD, DUPLEX_LEVEL(3000.0, 60.0, 900), DUPLEX_FREQ(400.0, 850)}},
        {"TX to DUPLEX", {KEY_RX, KEY_TX}, KEY_DUPLEX, 3.0, 3.0,
         {DUPLEX_VOLTS, DUPLEX_SINAD, DUPLEX_LEVEL(3000.0, 60.0, 900), DUPLEX_FREQ(400.0, 850)}},
        {"RX to DUPLEX, peaks", {KEY_TX, KEY_RX}, KEY_DUPLEX, 3.0, 3.0, {DUPLEX_PEAK(3.0, 0.06, 900)}},
        {"DUPLEX, FM to AM", {KEY_TX, KEY_DUPLEX}, KEY_AM_PERCENT, 3.0, 3.0,
         {DUPLEX_VOLTS, DUPLEX_LEVEL(0.0, 3.0, 6000), DUPLEX_PEAK(0.0, 3.0, 6000), DUPLEX_FREQ(0.0, 1200)}},
        {"DUPLEX to RX", {KEY_TX, KEY_DUPLEX}, KEY_RX, 3.0, 3.0, {RX_VOLTS, RX_SECOND(20.0), RX_FREQ}},
        {"SINAD to DIST'N", {KEY_TX, KEY_RX}, KEY_DISTORTION, 3.0, 3.0, {RX_VOLTS, RX_SECOND(10.0), RX_FREQ}},
    };

    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++)
        for (uint32_t seed = 1; seed <= 3; seed++)
            check_change(&cases[c], seed, 1000.0, 0, 18.0);
    end_realtime();
}

/*
 * Behind the 20 dB pad, which is in when a test begins, a weak transmitter leaves the demodulator silent or noisy, and
 * gives the RF counter a wrong number. DUPLEX took the pad out only in the third turn, after 1.5 s, and showed 0.0Hz,
 * 291 MHz and, from the lowest range of the peaks, 2.55 kHz until then. The transmitter test did so for 0.3 s.
 */
static void test_readings_of_a_weak_transmitter(void)
{
    static const struct {
        change_case change;
        double mw;
        uint8_t one_port;
    } cases[] = {
        {{"RX to TX, 4.9 mW", {KEY_TX, KEY_RX}, KEY_TX, 3.0, 3.0,
          {TX_CARRIER(800), TX_LEVEL(3000.0, 60.0, 500), TX_PEAK(3.0, 0.06, 500), TX_FREQ(400.0, 700)}}, 4.9, 0},
        {{"RX to TX, 4.9 mW, 15 kHz", {KEY_TX, KEY_RX}, KEY_TX, 15.0, 15.0,
          {TX_CARRIER(800), TX_LEVEL(15000.0, 300.0, 1350), TX_PEAK(15.0, 0.3, 1350), TX_FREQ(400.0, 700)}}, 4.9, 0},
        {{"RX to DUPLEX, 4.9 mW", {KEY_TX, KEY_RX}, KEY_DUPLEX, 3.0, 3.0,
          {DUPLEX_CARRIER(1100), DUPLEX_LEVEL(3000.0, 60.0, 900), DUPLEX_PEAK(3.0, 0.06, 900), DUPLEX_FREQ(400.0, 950)}},
         4.9, 0},
        {{"RX to DUPLEX, one port, 19.5 mW", {KEY_TX, KEY_RX}, KEY_DUPLEX, 3.0, 3.0,
          {DUPLEX_CARRIER(1100), DUPLEX_LEVEL(3000.0, 60.0, 900), DUPLEX_PEAK(3.0, 0.06, 900), DUPLEX_FREQ(400.0, 950)}},
         19.5, 1},
        {{"DUPLEX, one port, 19.5 mW, FM to phase modulation", {KEY_TX, KEY_DUPLEX}, KEY_PM, 3.0, 3.0,
          {DUPLEX_VOLTS, DUPLEX_LEVEL(7.5, 0.15, 1100), DUPLEX_PEAK(7.5, 0.15, 1100), DUPLEX_FREQ(400.0, 1100)}}, 19.5, 1},
    };

    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++)
        for (uint32_t seed = 1; seed <= 3; seed++) {
            change_case noisy = cases[c].change;

            check_change(&cases[c].change, seed, cases[c].mw, cases[c].one_port, 0.0);
            check_near(reading_value(READING_POWER) * 1000.0 / cases[c].mw, 1.0, 0.03, cases[c].change.name);
            for (size_t i = 0; i < 4; i++)
                noisy.readings[i].by_ms += 1000u; /* the peaks of the noise have to fall */
            check_change(&noisy, seed, cases[c].mw, cases[c].one_port, 18.0);
        }
    end_realtime();
}

/* The ways to another frequency of the receiver. */
typedef enum { WAY_BEFORE, WAY_RUNNING, WAY_TYPED, WAY_BACK } receiver_way;

static void type_transmitter_mhz(uint32_t hz)
{
    static const uint8_t digits[] = {KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9};
    char text[12];

    snprintf(text, sizeof text, "%u.%02u", (unsigned)(hz / 1000000u), (unsigned)(hz % 1000000u / 10000u));
    rt_key(KEY_FREQ);
    for (const char *c = text; *c; c++)
        rt_key(*c == '.' ? KEY_POINT : digits[*c - '0']);
    app_key(KEY_MHZ);
}

/* Once the receiver has moved to the transmitter, its modulation is measured anew. LEVEL went on with the noise from
 * before, or with what the lowest range can show, and was right only seconds later. Then it began anew at once, but the
 * receiver was not there yet: on the instrument LEVEL showed up to 12 kHz for 3 kHz, and was right after 3 to 6 s. */
static void test_modulation_after_retuning(void)
{
    static const struct {
        const char *name;
        uint8_t key;
        receiver_way way;
        uint32_t from_hz, to_hz;
        double mw, noise_khz;
        unsigned set_by_ms; /* the receiver is set to the new frequency */
    } cases[] = {
        {"RX to TX, 10 W elsewhere", KEY_TX, WAY_BEFORE, 145500000u, 433000000u, 10000.0, 18.0, 1100},
        {"RX to TX, 20 mW elsewhere", KEY_TX, WAY_BEFORE, 145500000u, 433000000u, 20.0, 0.0, 1100},
        {"RX to TX, 20 mW far away for the oscillator", KEY_TX, WAY_BEFORE, 68950000u, 82600000u, 20.0, 0.0, 1100},
        {"RX to TX, 20 mW far away, back", KEY_TX, WAY_BEFORE, 82600000u, 68950000u, 20.0, 0.0, 1100},
        {"RX to TX, 100 mW at 1 GHz", KEY_TX, WAY_BEFORE, 2000000u, 1000000000u, 100.0, 0.0, 1100},
        {"TX, 10 W moves", KEY_TX, WAY_RUNNING, 145500000u, 433000000u, 10000.0, 18.0, 1250},
        {"TX, 20 mW moves", KEY_TX, WAY_RUNNING, 145500000u, 433000000u, 20.0, 0.0, 1000},
        {"TX, 20 mW moves by a channel", KEY_TX, WAY_RUNNING, 145500000u, 145600000u, 20.0, 0.0, 1000},
        {"TX, 20 mW moves by 12.5 kHz", KEY_TX, WAY_RUNNING, 145500000u, 145512500u, 20.0, 0.0, 1000},
        {"TX, 5 mW moves", KEY_TX, WAY_RUNNING, 145500000u, 433000000u, 5.0, 0.0, 1000},
        {"TX, frequency typed", KEY_TX, WAY_TYPED, 82600000u, 68950000u, 20.0, 0.0, 10},
        {"TX, frequency typed, noise", KEY_TX, WAY_TYPED, 433000000u, 145500000u, 20.0, 18.0, 10},
        {"DUPLEX to TX", KEY_TX, WAY_BACK, 433000000u, 145500000u, 20.0, 0.0, 10},
        {"RX to DUPLEX, 10 W elsewhere", KEY_DUPLEX, WAY_BEFORE, 145500000u, 433000000u, 10000.0, 18.0, 1000},
        {"RX to DUPLEX, 10 W elsewhere, no noise", KEY_DUPLEX, WAY_BEFORE, 145500000u, 433000000u, 10000.0, 0.0, 1000},
        {"RX to DUPLEX, 20 mW elsewhere", KEY_DUPLEX, WAY_BEFORE, 145500000u, 433000000u, 20.0, 0.0, 1000},
        {"RX to DUPLEX, 20 mW far away", KEY_DUPLEX, WAY_BEFORE, 68950000u, 82600000u, 20.0, 0.0, 1000},
        {"DUPLEX, 10 W moves", KEY_DUPLEX, WAY_RUNNING, 145500000u, 433000000u, 10000.0, 18.0, 1250},
        {"DUPLEX, 20 mW moves", KEY_DUPLEX, WAY_RUNNING, 145500000u, 433000000u, 20.0, 0.0, 1000},
    };

    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++)
        for (uint32_t seed = 1; seed <= 3; seed++) {
            unsigned set = 0, there = 0, level = 0, tone = 0, power = 0, wrong = 0;
            uint32_t start;
            char what[128];

            power_on_realtime(seed);
            machine_set_noise(&m, cases[c].noise_khz);
            machine_set_af_input(&m, 0.5, 1000.0, 20.0);
            machine_set_rf_modulation(&m, 3.0, 400.0);
            machine_set_rf_input(&m, cases[c].way == WAY_BACK ? cases[c].to_hz : cases[c].from_hz, cases[c].mw, false);
            rt_key(cases[c].way == WAY_RUNNING ? cases[c].key : KEY_TX);
            run_us(6000000 + seed * 310000u);
            if (cases[c].way == WAY_BACK) { /* the transmitter test was there, DUPLEX is elsewhere */
                machine_set_rf_input(&m, cases[c].from_hz, cases[c].mw, false);
                rt_key(KEY_DUPLEX);
                run_us(6000000);
            } else if (cases[c].way == WAY_TYPED) {
                type_transmitter_mhz(cases[c].from_hz);
                run_us(3000000);
            } else if (cases[c].way == WAY_BEFORE) {
                rt_key(KEY_RX);
            }
            machine_set_rf_input(&m, cases[c].to_hz, cases[c].mw, false);
            if (cases[c].way == WAY_TYPED) {
                type_transmitter_mhz(cases[c].to_hz);
            } else if (cases[c].way != WAY_RUNNING) {
                run_us(cases[c].way == WAY_BEFORE ? 500000 : 0);
                app_key(cases[c].key);
            }
            start = hal_millis();
            for (unsigned ms = 1; ms <= 6500 && (!set || ms < there + 1500u); ms = hal_millis() - start) {
                double deviation, peak, hz;
                machine_state now;

                run_us(1000);
                now = rt_state();
                deviation = reading_value(READING_MOD_LEVEL);
                peak = reading_value(READING_PEAK_POS);
                hz = reading_value(READING_MOD_FREQ);
                if (!set && now.receiver_set && !now.receiver_tuned)
                    set = ms;
                if (set && !now.receiver_tuned)
                    there = ms + 1u;
                if (!set || ms < set + 10u) /* one pass of the main loop */
                    continue;
                wrong += (deviation >= 0.0 && fabs(deviation - 3000.0) > 100.0) || (peak >= 0.0 && fabs(peak - 3000.0) > 100.0)
                         || (hz >= 0.0 && fabs(hz - 400.0) > 2.0);
                if (deviation < 0.0)
                    level = ms;
                if (hz < 0.0)
                    tone = ms;
                if (fabs(reading_value(READING_POWER) * 1000.0 / cases[c].mw - 1.0) > 0.05)
                    power = ms;
            }
            snprintf(what, sizeof what, "%s, seed %u: set after %u ms, there after %u ms", cases[c].name, (unsigned)seed, set,
                     there);
            check_value(set > 0 && set <= cases[c].set_by_ms && there >= set, 1, what);
            snprintf(what, sizeof what, "%s, seed %u: wrong numbers after that, in ms", cases[c].name, (unsigned)seed);
            check_value(wrong, 0, what);
            snprintf(what, sizeof what, "%s, seed %u: there after %u ms, LEVEL, MOD FREQ, POWER after %u, %u, %u ms",
                     cases[c].name, (unsigned)seed, there, level, tone, power);
            check_value(level <= there + 700u && tone <= there + 700u && power <= there + 700u, 1, what);
            snprintf(what, sizeof what, "%s, seed %u: LEVEL waits for three readings of the power: %u ms", cases[c].name,
                     (unsigned)seed, level - set);
            check_value(level >= set + 700u, 1, what); /* and two passes for the peaks */
            if (getenv("VERBOSE"))
                printf("note: %s set %u wrong %u\n", what, set, wrong);
        }
    end_realtime();
}

/* Where the receiver finds nothing, the modulation readings come back after 5 s, also with a transmitter on the frequency
 * it came from. */
static void test_modulation_without_a_signal(void)
{
    for (int elsewhere = 0; elsewhere < 2; elsewhere++) {
        unsigned level = 0, tone = 0;
        uint32_t start;
        char what[128];

        power_on_realtime(1);
        machine_set_noise(&m, 0.0);
        if (elsewhere) {
            machine_set_rf_input(&m, 145500000u, 20.0, false);
            machine_set_rf_modulation(&m, 3.0, 400.0);
        }
        rt_key(KEY_TX);
        run_us(6000000);
        check_value(reading_value(READING_MOD_LEVEL) >= 0.0 && reading_value(READING_MOD_FREQ) >= 0.0, 1, "TX before");
        type_transmitter_mhz(433000000u);
        start = hal_millis();
        for (unsigned ms = 0; ms <= 7000; ms = hal_millis() - start) {
            run_us(1000);
            if (reading_value(READING_MOD_LEVEL) < 0.0)
                level = ms;
            if (reading_value(READING_MOD_FREQ) < 0.0)
                tone = ms;
        }
        snprintf(what, sizeof what, "a frequency typed, a signal %s: LEVEL comes after %u, MOD FREQ after %u ms",
                 elsewhere ? "elsewhere" : "nowhere", level, tone);
        check_value(level >= 5000u && level <= 5600u && tone >= 5000u && tone <= 6000u, 1, what);

        /* The same frequency once more moves nothing. */
        type_transmitter_mhz(433000000u);
        level = 0;
        for (unsigned ms = 1; ms <= 1000; ms++) {
            run_us(1000);
            level += reading_value(READING_MOD_LEVEL) < 0.0;
        }
        check_value(level, 0, "the same frequency typed again: LEVEL stays");
    }
    end_realtime();
}

/* The self test has its own times for the receiver, as in the original: its peak detectors are off for the switching of
 * each pass only, also when it begins while the receiver moves. */
static void test_selftest_while_the_receiver_moves(void)
{
    double off = 0.0, longest = 0.0;
    char what[96];

    power_on_realtime(1);
    machine_set_rf_input(&m, 145500000u, 20.0, false);
    machine_set_rf_modulation(&m, 3.0, 1000.0);
    rt_key(KEY_TX);
    run_us(5000000);
    type_transmitter_mhz(433000000u);
    start_selftest();
    run_us(50000);
    for (uint64_t start = m.cpu.cycles, last = start; last < start + ticks(48000000);) {
        run_us(500);
        off = m.io[REG_RANGE_E3E - IO_BASE] & 0x01u ? off + (double)(m.cpu.cycles - last) / ticks(1000) : 0.0;
        longest = fmax(longest, off);
        last = m.cpu.cycles;
    }
    snprintf(what, sizeof what, "self test while the receiver moves: peak detectors off for %.0f ms at the most", longest);
    /* up to one measuring cycle of about 150 ms, depending on where in it a test begins */
    check_value(longest > 5.0 && longest < 200.0, 1, what);
    end_realtime();
}

/* Of a transmitter whose frequency readings never agree, the receiver follows every third one. Its modulation readings
 * stay on the screen, or there would never be any. */
static void test_modulation_beside_an_unsteady_counter(void)
{
    static const uint32_t hz[] = {101777000u, 210344000u, 87102000u, 163122000u, 142283000u, 197217000u, 96282000u};
    unsigned empty = 0, moves = 0;
    double before = 0.0;

    power_on_realtime(1);
    rt_key(KEY_TX);
    for (unsigned i = 0, ms = 0; ms < 12000; ms++) {
        if (ms % 100u == 0)
            machine_set_rf_input(&m, hz[i++ % 7u], 1000.0, false);
        run_us(1000);
        if (ms >= 6000u) {
            moves += rt_state().receiver_hz != before;
            empty += reading_value(READING_MOD_LEVEL) < 0.0;
        }
        before = rt_state().receiver_hz;
    }
    check_value(moves > 100u, 1, "a counter without two readings alike: the receiver moves");
    check_value(empty, 0, "a counter without two readings alike: LEVEL stays");
    end_realtime();
}

/* A test begins to count the readings that are off anew. It went on with those of the test before, so that the first one
 * could move the receiver from its transmitter. */
static void test_one_reading_moves_no_receiver(void)
{
    static const uint8_t keys[] = {KEY_TX, KEY_DUPLEX};

    for (size_t k = 0; k < sizeof keys; k++) {
        unsigned ramp = 0; /* no two readings of it agree */

        power_on_realtime(1);
        machine_set_rf_input(&m, 145500000u, 1000.0, false);
        rt_key(KEY_TX);
        run_us(4000000);
        for (int reading = 0; reading < 2; reading++) { /* the third would move it */
            double before = tx_measured_hz();

            for (int ms = 0; ms < 3000 && fabs(tx_measured_hz() - before) < 5000.0; ms++) {
                machine_set_rf_input(&m, 100000000u + ramp++ * 50000u, 1000.0, false);
                run_us(1000);
            }
        }
        app_key(KEY_RX);
        app_key(keys[k]);
        for (int ms = 0; ms < 3000 && tx_measured_hz() == 0.0; ms++) {
            machine_set_rf_input(&m, 100000000u + ramp++ * 50000u, 1000.0, false);
            run_us(1000);
        }
        check_value(tx_measured_hz() > 100e6 && fabs(tx_measured_hz() - 145.5e6) > 10000.0, 1, "one reading that is off");
        machine_set_rf_input(&m, 145500000u, 1000.0, false);
        run_us(20000);
        check_value(rt_state().receiver_tuned, 1, k ? "DUPLEX: the receiver stays after one reading that is off"
                                                    : "transmitter test: the receiver stays after one reading that is off");
    }
    end_realtime();
}

/* The transmitter's first turn in DUPLEX is a long one. It must not take DUPLEX away from its receiver half: neither again
 * and again, where the counter gives no two readings alike and the receiver retunes all the time, nor until the peak
 * detectors have lost a large deviation from before. */
static void test_duplex_keeps_its_receiver(void)
{
    static const uint32_t hz[] = {101777000u, 210344000u, 87102000u, 163122000u, 142283000u, 197217000u, 96282000u};
    unsigned slowest = 0;
    char what[80];

    power_on_realtime(1);
    machine_set_af_input(&m, 0.5, 1000.0, 20.0);
    machine_set_rf_input(&m, hz[0], 1000.0, false);
    rt_key(KEY_DUPLEX);
    for (unsigned i = 0, ms = 0, since = 0; ms < 9000; ms++) {
        if (ms % 100u == 0)
            machine_set_rf_input(&m, hz[i++ % 7u], 1000.0, false);
        if (ms >= 3000u && (ms - 3000u) % 1000u == 0) {
            machine_set_af_input(&m, ms % 2000u ? 0.4 : 0.5, 1000.0, 20.0);
            since = ms;
        }
        run_us(1000);
        if (since && fabs(reading_value(READING_AF_LEVEL) - (since % 2000u ? 0.4 : 0.5)) > 0.005 && ms - since > slowest)
            slowest = ms - since;
    }
    check_value(slowest < 450u, 1, "DUPLEX beside a counter that gives noise: AF VOLTS follows within 0.45 s");

    slowest = 0;
    power_on_realtime(1);
    machine_set_af_input(&m, 0.5, 1000.0, 20.0);
    machine_set_rf_modulation(&m, 15.0, 400.0);
    machine_set_rf_input(&m, 145500000u, 1000.0, false);
    rt_key(KEY_TX);
    run_us(3000000);
    machine_set_rf_modulation(&m, 0.0, 400.0);
    app_key(KEY_DUPLEX);
    run_us(400000); /* the first receiver half is over */
    machine_set_af_input(&m, 0.4, 1000.0, 20.0);
    for (unsigned ms = 1; ms < 4000; ms++) {
        run_us(1000);
        if (fabs(reading_value(READING_AF_LEVEL) - 0.4) > 0.005)
            slowest = ms;
    }
    check_value(slowest > 900u && slowest < 1750u, 1, "DUPLEX with peaks from before: AF VOLTS follows after 1.5 s");

    /* Nor while the receiver runs after a transmitter that hops. */
    slowest = 0;
    power_on_realtime(1);
    machine_set_af_input(&m, 0.5, 1000.0, 20.0);
    rt_key(KEY_DUPLEX);
    for (unsigned ms = 0, since = 0; ms < 20000; ms++) {
        if (ms % 1300u == 0)
            machine_set_rf_input(&m, ms % 2600u ? 82600000u : 68950000u, 1000.0, false);
        if (ms >= 3000u && (ms - 3000u) % 1900u == 0) {
            machine_set_af_input(&m, (ms - 3000u) % 3800u ? 0.4 : 0.5, 1000.0, 20.0);
            since = ms;
        }
        run_us(1000);
        if (since && fabs(reading_value(READING_AF_LEVEL) - ((since - 3000u) % 3800u ? 0.4 : 0.5)) > 0.005 && ms - since > slowest)
            slowest = ms - since;
    }
    snprintf(what, sizeof what, "DUPLEX beside a transmitter that hops: AF VOLTS follows after %u ms", slowest);
    check_value(slowest < 1750u, 1, what);

    /* Without a transmitter there is nothing to wait for while the receiver moves. */
    slowest = 0;
    power_on_realtime(1);
    machine_set_af_input(&m, 0.5, 1000.0, 20.0);
    rt_key(KEY_TX);
    run_us(6000000);
    type_transmitter_mhz(433000000u);
    rt_key(KEY_DUPLEX);
    run_us(2000000);
    for (unsigned ms = 0, since = 0; ms < 2700; ms++) {
        if (ms % 900u == 0) {
            machine_set_af_input(&m, ms % 1800u ? 0.5 : 0.4, 1000.0, 20.0);
            since = ms;
        }
        run_us(1000);
        if (fabs(reading_value(READING_AF_LEVEL) - (since % 1800u ? 0.5 : 0.4)) > 0.005 && ms - since > slowest)
            slowest = ms - since;
    }
    snprintf(what, sizeof what, "DUPLEX without a transmitter, the receiver moves: AF VOLTS follows after %u ms", slowest);
    check_value(slowest > 0 && slowest < 450u, 1, what);
    end_realtime();
}

/* A transmitter without modulation gives MOD FREQ 0.0Hz. That made NO SIGNAL of a good signal at AF INPUT, until the
 * counter had a reading of it. */
static void test_no_signal_from_other_test(void)
{
    unsigned wrong = 0;

    power_on_realtime(1);
    machine_set_af_input(&m, 0.5, 1000.0, 20.0);
    machine_set_rf_input(&m, 145500000u, 1000.0, false);
    machine_set_rf_modulation(&m, 0.0, 400.0);
    rt_key(KEY_TX);
    run_us(5000000);
    check_text(readings_get(READING_MOD_FREQ), "0.0Hz", "MOD FREQ of a transmitter without modulation");
    app_key(KEY_RX);
    for (int ms = 0; ms < 1000; ms++) {
        run_us(1000);
        wrong += screen_has("NO SIGNAL");
    }
    check_value(wrong, 0, "TX to RX: NO SIGNAL beside a good one, in ms");
    end_realtime();
}

/* The menus and RS draw the same test again: its last readings are still its own. */
static void test_readings_after_redraw(void)
{
    power_on_realtime(1);
    machine_set_af_input(&m, 0.5, 1000.0, 20.0);
    machine_set_rf_input(&m, 145500000u, 1000.0, false);
    machine_set_rf_modulation(&m, 3.0, 400.0);
    machine_gpib_set_remote(&m, true);
    run_us(3000000);
    gpib_send_line("RS");
    check_row(11, "FREQ: 1.000kHz", "RX: AF FREQ right after RS");
    gpib_send_line("TX");
    run_us(5000000);
    gpib_send_line("RS");
    check_row(6, "MOD FREQ : 400.0Hz", "TX: MOD FREQ right after RS");
    check_near(reading_value(READING_MOD_LEVEL), 3000.0, 60.0, "TX: the deviation over GPIB right after RS");
    gpib_send_line("DX");
    run_us(5000000);
    gpib_send_line("RS");
    check_row(7, "FREQ: 400.0Hz", "DUPLEX: MOD FREQ right after RS");
    end_realtime();
}

/* ---- what the generator can make --------------------------------------------------------------- */

/* The generator's frequency is that on the screen. */
static void check_shown_rf(const char *shown, const char *what)
{
    check_row(2, shown, what);
    check_rf_hz(round(strtod(shown, NULL) * 1e6), what);
}

static void type_rf_freq(const char *mhz)
{
    for (; *mhz; mhz++) {
        static const uint8_t digits[] = {KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9};

        rt_key(*mhz == '.' ? KEY_POINT : digits[*mhz - '0']);
    }
    rt_key(KEY_MHZ);
}

/* The generator has steps of 50 Hz, from 530 MHz on of 100 Hz. The screen kept a finer frequency, and the generator made
 * the next lower one: 849.9999 MHz for 849.99999. The original refuses such a frequency; here the nearest one that the
 * generator can make is set and shown. */
static void test_rf_resolution(void)
{
    static const struct {
        const char *typed, *shown;
    } typed[] = {
        {"849.99999", "850.00000MHz"}, {"600.00004", "600.00000MHz"}, {"600.00005", "600.00010MHz"},
        {"530.00001", "530.00000MHz"}, {"529.99999", "530.00000MHz"}, {"529.99997", "529.99995MHz"},
        {"300.00002", "300.00000MHz"}, {"300.00003", "300.00005MHz"}, {"145.50005", "145.50005MHz"},
        {"0.40001", ".40000MHz"},      {"999.99999", "1000.0000MHz"},
    };
    /* Steps of 6.25 kHz: from 530 MHz on every other one lies between two frequencies of the generator, and they
     * still add up. */
    static const char *const steps[] = {"529.98750MHz", "529.99375MHz", "530.00000MHz", "530.00630MHz",
                                        "530.01250MHz", "530.01880MHz", "530.02500MHz"};
    enum { STEPS = sizeof steps / sizeof steps[0] };
    instrument_settings s;

    power_on_realtime(1);
    rt_key(KEY_RF_GEN);
    rt_key(KEY_FREQ);
    for (size_t i = 0; i < sizeof typed / sizeof typed[0]; i++) {
        type_rf_freq(typed[i].typed);
        check_shown_rf(typed[i].shown, "a typed frequency");
    }

    machine_gpib_set_remote(&m, true);
    rt_gpib("RGFR529.9875MZDI6.25KZ");
    for (int i = 0; i < STEPS; i++) {
        check_shown_rf(steps[i], "steps of 6.25 kHz up");
        rt_gpib("FU");
    }
    for (int i = STEPS - 1; i >= 0; i--) {
        rt_gpib("FD");
        check_shown_rf(steps[i], "steps of 6.25 kHz down");
    }
    for (int i = 0; i < 16; i++)
        rt_gpib("FU");
    check_shown_rf("530.08750MHz", "16 steps of 6.25 kHz add up to 100 kHz");
    rt_gpib("FU");
    check_shown_rf("530.09380MHz", "a step of 6.25 kHz above 530 MHz");
    rt_gpib("RGFR600.1MZ");
    rt_gpib("FU");
    check_shown_rf("600.10630MHz", "a step of 6.25 kHz after a typed frequency");
    machine_gpib_set_remote(&m, false);
    run_us(10000);
    app_knob(1);
    check_shown_rf("600.10640MHz", "the knob up");
    app_knob(-1);
    app_knob(-1);
    check_shown_rf("600.10620MHz", "the knob down");

    /* A setting stored by an earlier version. */
    app_get_settings(&s);
    s.rf_hz = 600123460u;
    check_value(settings_store(5, &s), 1, "STORE 05");
    rt_slot(KEY_RECALL, KEY_5);
    check_shown_rf("600.12350MHz", "RECALL");

    machine_set_rf_input(&m, 600000053u, 1000.0, false);
    rt_key(KEY_TX);
    run_us(5000000);
    rt_key(KEY_RX);
    rt_key(KEY_RX_EQUALS_TX);
    check_shown_rf("600.00010MHz", "RX=TX FREQ");
    end_realtime();
}

/* After a self test from the transmitter test, the generator had the level of the receiver test until HELP closed. */
static void test_level_after_selftest(void)
{
    power_on_realtime(1);
    machine_gpib_set_remote(&m, true);
    rt_gpib("IP0RGLV-30DM");
    check_level(-30.0, "-30.0dBm", "level of the receiver test");
    rt_gpib("TX");
    check_value(rt_state().generator_dbm < -95.0, 1, "transmitter test: generator parked");
    machine_gpib_set_remote(&m, false);
    run_us(10000);
    start_selftest();
    run_us(3000000);
    rt_key(KEY_HOLD_DISPLAY);
    run_us(100000);
    check_value(help_active() && !selftest_active(), 1, "self test over, HELP still open");
    check_value(rt_state().generator_dbm < -95.0, 1, "after the self test, HELP still open: generator parked");
    check_value(LAST_REG(REG_ATTEN) & GENERATOR_AT_BNC, app_input_select() ? GENERATOR_AT_BNC : 0,
                "after the self test, HELP still open: generator at the other socket");
    rt_key(KEY_HOLD_DISPLAY);
    run_us(100000);
    check_value(app_is_transmit() && !help_active(), 1, "transmitter test again");
    check_value(rt_state().generator_dbm < -95.0, 1, "transmitter test after a self test: generator parked");
    rt_key(KEY_RX);
    run_us(100000);
    check_level(-30.0, "-30.0dBm", "level of the receiver test after all that");

    start_selftest(); /* from the receiver test, its level comes back at once */
    run_us(3000000);
    rt_key(KEY_HOLD_DISPLAY);
    run_us(100000);
    check_value(help_active() && !selftest_active(), 1, "self test from the receiver test over, HELP still open");
    check_level(-30.0, NULL, "after a self test from the receiver test");
    end_realtime();
}

/* The board keeps the calibration data. PO and DU did not tell that they wrote nothing. */
static void test_refused_writes(void)
{
    enum { ERROR_BITS = 0x2F, FIRST = 0x7A7 }; /* F7A7 and F7AA are calibration data, the two between are settings */
    uint8_t saved[4], store_disable = m.eeprom[PARAM_STORE_DISABLE - 0xF000u];

    app_init();
    poll_all();
    machine_gpib_set_remote(&m, true);
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = 0;
    memcpy(saved, &m.eeprom[FIRST], sizeof saved);
    memcpy(&m.eeprom[FIRST], (const uint8_t[]){10, 0, 0, 20}, sizeof saved);
    calibration_locked = 1;

    gpib_send_line("PO63399,11");
    check_value(m.eeprom[FIRST], 10, "PO to calibration data writes nothing");
    check_value(machine_gpib_serial_poll(&m) & ERROR_BITS, 0x28, "PO to calibration data: data error");
    gpib_send_line("PG");
    gpib_send_line("PO63399,10");
    check_value(machine_gpib_serial_poll(&m) & ERROR_BITS, 0, "PO of what is there already: no error");
    gpib_send_line("DU63399,11,1,1,20");
    check_value(m.eeprom[FIRST], 10, "DU to calibration data writes nothing");
    check_value(m.eeprom[FIRST + 1] + m.eeprom[FIRST + 2], 2, "DU: the settings after it");
    check_value(machine_gpib_serial_poll(&m) & ERROR_BITS, 0x28, "DU to calibration data: data error");
    gpib_send_line("PG");
    gpib_send_line("DU63400,0,0");
    check_value(m.eeprom[FIRST + 1] + m.eeprom[FIRST + 2], 0, "DU to settings only");
    check_value(machine_gpib_serial_poll(&m) & ERROR_BITS, 0, "DU to settings only: no error");

    calibration_locked = 0;
    gpib_send_line("PO63399,12");
    check_value(m.eeprom[FIRST], 12, "PO to calibration data on a board that takes it");
    check_value(machine_gpib_serial_poll(&m) & ERROR_BITS, 0, "PO to calibration data on a board that takes it: no error");
    memcpy(&m.eeprom[FIRST], saved, sizeof saved);
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = store_disable;
    machine_gpib_set_remote(&m, false);
    app_init();
    poll_all();
}

/* The pad of the N socket as measured (F694): it moves the generator at N, and nothing else. */
static void test_n_pad(void)
{
    static const uint8_t not_calibrated[] = {0, 1, 169, 200, 231, 0xFF};
    uint8_t calibration[0x17], pad = m.eeprom[0x694], store_disable = m.eeprom[PARAM_STORE_DISABLE - 0xF000u];
    char what[60];
    int differ = 0;

    memcpy(calibration, &m.eeprom[0x700], sizeof calibration);
    memset(&m.eeprom[0x700], 0, sizeof calibration);
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = 0;
    erase_response_table();
    app_init();
    poll_all();

    for (size_t i = 0; i < sizeof not_calibrated; i++) {
        m.eeprom[0x694] = not_calibrated[i];
        snprintf(what, sizeof what, "F694 = %d: the pad counts as 20 dB", not_calibrated[i]);
        check_value(same_regs(level_at(30000000, -500, 0), expected_regs(3000, 0)), 1, what);
    }
    m.eeprom[0x694] = 170;
    check_value(same_regs(level_at(30000000, -500, 0), expected_regs(3300, 0)), 1, "a pad of 17 dB: 3 dB more attenuation");
    m.eeprom[0x694] = 230;
    check_value(same_regs(level_at(30000000, -500, 0), expected_regs(2700, 0)), 1, "a pad of 23 dB: 3 dB less attenuation");

    /* Every level of both sockets with a pad of 20.5 dB. */
    m.eeprom[0x694] = 205;
    for (int tenths = 0; tenths <= 1200; tenths++) {
        int32_t fine = tenths * 10 - 50;

        differ += !same_regs(level_at(30000000, (int16_t)(-tenths), 1), expected_regs(tenths * 10, 1));
        differ += !same_regs(level_at(30000000, (int16_t)(-tenths - 200), 0), expected_regs(fine < 0 ? 0 : fine, 0));
    }
    check_value(differ, 0, "20.5 dB: BNC as before, N 0.5 dB higher, at the top as high as it goes");

    /* One port: 26 dB to the socket, of which the pad is a part. Not where no socket is in the path. */
    level_entered();
    level_set_one_port(-900);
    check_value(same_regs(read_level_regs(), expected_regs(6400 - 50, 0)), 1, "one port: 0.5 dB higher");
    level_entered();
    level_set_self_test(50);
    check_value(same_regs(read_level_regs(), expected_regs(500, 0)), 1, "self test: as before");
    level_entered();
    level_set_parked(0);
    check_value(same_regs(read_level_regs(), expected_regs(10000, 0)), 1, "parked: as before");
    check_value(level_socket_loss(0), 200, "the power meter and the level range keep their 20 dB");

    /* Together with the frequency response, and after a change of the frequency alone. */
    machine_gpib_set_remote(&m, true);
    write_test_table();
    check_value(same_regs(level_at(2500000, -500, 0), expected_regs(3000 + 120 - 50, 0)), 1, "with -1.2 dB of the table");
    level_at(30000000, -550, 0); /* away from the ends of a step, where it would keep the step in use */
    synth_set_frequency(2500000);
    check_value(same_regs(read_level_regs(), expected_regs(3500 + 120 - 50, 0)), 1, "a new frequency: both corrections");
    synth_set_frequency(30000000);
    check_value(same_regs(read_level_regs(), expected_regs(3500 - 50, 0)), 1, "back at 300 MHz: the pad alone");
    erase_response_table();

    /* Written over GPIB, it acts from the next level on. */
    m.eeprom[0x694] = 0;
    gpib_send_line("RXIP1RGFR300MZLV-50DM");
    check_value(same_regs(read_level_regs(), expected_regs(3000, 0)), 1, "GPIB, -50 dBm at N, not calibrated");
    gpib_send_line("PO63124,205");
    check_value(m.eeprom[0x694], 205, "PO63124: the pad stored");
    gpib_send_line("RGLV-60DM");
    gpib_send_line("RGLV-50DM");
    check_value(same_regs(read_level_regs(), expected_regs(3000 - 50, 0)), 1, "GPIB, -50 dBm at N with the pad");
    check_text(readings_get(READING_GEN_LEVEL), "-50.0dBm", "the level shown stays the one asked for");

    machine_gpib_set_remote(&m, false);
    m.eeprom[0x694] = pad;
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = store_disable;
    memcpy(&m.eeprom[0x700], calibration, sizeof calibration);
    app_init();
    poll_all();
}

/* One line may ask for several answers, and the controller reads them one by one. After each of them it stops listening
 * before it takes the talk address away, and the chip loses what the talker sends meanwhile. */
static void test_gpib_several_answers(void)
{
    static const uint8_t values[] = {184, 196, 199, 10, 10, 20, 5, 5, 0, 255, 7, 100};
    static uint8_t saved[sizeof m.eeprom];
    char command[128] = "", answer[64], want[8], what[64];
    size_t used = 0, count = sizeof values;

    memcpy(saved, m.eeprom, sizeof saved);
    app_init();
    poll_all();
    machine_gpib_set_remote(&m, true);
    for (size_t i = 0; i < count; i++) {
        m.eeprom[0x700u + i] = values[i];
        used += (size_t)snprintf(command + used, sizeof command - used, "PE%u", 0xF700u + (unsigned)i);
    }
    for (int round = 0; round < 3; round++) {
        gpib_send_line(command);
        for (size_t i = 0; i < count; i++) {
            gpib_read_line(answer, sizeof answer);
            snprintf(want, sizeof want, "%u", values[i]);
            snprintf(what, sizeof what, "twelve answers to one line, round %d, answer %u", round + 1, (unsigned)i + 1u);
            check_text(answer, want, what);
        }
    }

    /* What is left of a line goes with PG, also the character that was lost. */
    gpib_send_line(command);
    gpib_read_line(answer, sizeof answer);
    gpib_send_line("PG");
    gpib_send_line("PE63235");
    gpib_read_line(answer, sizeof answer);
    check_text(answer, "10", "nothing of the answers before PG");
    memcpy(m.eeprom, saved, sizeof saved);
    machine_gpib_set_remote(&m, false);
    app_init();
    poll_all();
}

enum { GPIB_SERIAL_POLL = 0xE04B, GPIB_AUX = 0xE04D, GPIB_EOS = 0xE04F };

static uint32_t gpib_commands(void) { return m.io_writes[GPIB_AUX - IO_BASE]; }
static int gpib_is_controller(void) { return (m.gpib_addr_status & 0x80u) != 0; }

static void poll_ms(unsigned ms)
{
    uint32_t start = hal_millis();

    while (hal_millis() - start < ms)
        poll_all();
}

/* A disturbed command of the controller makes the chip the controller in charge: it holds the bus. The firmware takes it
 * off again after 100 ms, and the controller goes on where it was: status byte, answers and settings are kept. */
static void test_gpib_released(void)
{
    enum { RAM_FF00 = 0xFF00 - 0xF800 };
    static const char *const names[] = {"bus released", "bus released, a program has the serial port open"};
    char answer[64], what[96];
    uint8_t status, store_disable = m.eeprom[PARAM_STORE_DISABLE - 0xF000u];

    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = 0; /* PO allowed */
    for (int serial_in_use = 0; serial_in_use < 2; serial_in_use++) {
        app_init();
        poll_all();
        machine_gpib_set_remote(&m, true);
        m.ram[RAM_FF00] = 76;
        gpib_send_line("SQ1EXDG1");
        gpib_send_line("PE65280"); /* an answer that waits */
        gpib_send_line("PO130816,1"); /* a data error, which requests service */
        status = m.io[GPIB_SERIAL_POLL - IO_BASE];
        check_value(status & 0x68, 0x68, "service requested before the bus is taken");
        check_row(16, "rem", "remote before the bus is taken");
        if (serial_in_use) {
            serial_open();
            poll_all();
        }

        debug_text[0] = 0;
        machine_gpib_take_control(&m);
        machine_gpib_send(&m, "PO65280,77");
        poll_ms(60);
        check_value(gpib_is_controller(), 1, "the bus is held for a while");
        check_value(m.ram[RAM_FF00], 76, "nobody gets through meanwhile");
        poll_ms(60);
        check_value(gpib_is_controller(), 0, names[serial_in_use]);
        check_value(strstr(debug_text, "bus released") != NULL, 1, "bus released: debug message");
        snprintf(what, sizeof what, "%s: status byte", names[serial_in_use]);
        check_value(m.io[GPIB_SERIAL_POLL - IO_BASE], status, what);
        snprintf(what, sizeof what, "%s: end byte", names[serial_in_use]);
        check_value(m.io[GPIB_EOS - IO_BASE], 0x03, what);

        if (serial_in_use) {
            check_serial("++addr\r", "1\r\n", "bus released: the serial port answers");
            serial_close();
            poll_all();
        }
        check_row_has(16, "rem", 0, "bus released: local until addressed");
        check_row_has(18, "adr", 0, "bus released: not addressed");
        check_row(20, "srq", "bus released: the service request stays");
        check_value(machine_gpib_serial_poll(&m), status, "bus released: a serial poll");
        machine_gpib_set_remote(&m, true);
        gpib_read_line(answer, sizeof answer);
        check_text(answer, "76", "bus released: the answer that waited");
        gpib_send_line("PO65280,78");
        check_value(m.ram[RAM_FF00], 78, "bus released: the next command");
        gpib_send_line("DG0");
    }

    /* A controller that frees the bus in time finds the chip as it was, and each time counts from its own start. */
    app_init();
    poll_all();
    uint32_t commands = gpib_commands();
    for (int i = 0; i < 5; i++) {
        machine_gpib_take_control(&m);
        poll_ms(60);
        m.gpib_addr_status = 0; /* Interface Clear */
        poll_ms(1);
    }
    check_value((long)(gpib_commands() - commands), 0, "bus freed by the controller: the chip is left alone");

    /* Talk only, for a printer: an Intel 8291A shows that mode in the bit that says controller in the uPD7210. */
    m.gpib_switches = (uint8_t)~0x26u;
    m.gpib_8291a = true;
    app_init();
    poll_all();
    commands = gpib_commands();
    check_value(hal_read(0xE04C) & 0x80, 0x80, "an 8291A shows talk only");
    poll_ms(300);
    check_value((long)(gpib_commands() - commands), 0, "talk-only mode of an 8291A: the chip is left alone");
    m.gpib_8291a = false;
    m.gpib_switches = (uint8_t)~6u;

    /* Without the option there is no chip to look after. */
    gpib_missing = 1;
    app_init();
    poll_all();
    commands = gpib_commands();
    poll_ms(300);
    check_value((long)(gpib_commands() - commands), 0, "no GPIB board: nothing written to it");
    gpib_missing = 0;
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = store_disable;
    machine_gpib_set_remote(&m, false);
    app_init();
    poll_all();
}

/* HELP returns to local, and the controller gets the instrument back by addressing it. An Intel 8291A needs other
 * commands for that than a uPD7210. */
static void test_gpib_return_to_local(void)
{
    static const char *const names[] = {"uPD7210", "8291A"};
    char what[64];

    for (int intel = 0; intel < 2; intel++) {
        m.gpib_8291a = intel;
        app_init();
        poll_all();
        for (int round = 0; round < 2; round++) {
            gpib_send_line("PG");
            machine_gpib_set_remote(&m, true);
            poll_all();
            snprintf(what, sizeof what, "%s: remote, round %d", names[intel], round + 1);
            check_value(gpib_front_panel_key(KEY_TX), 0, what);
            machine_gpib_set_lockout(&m, true);
            poll_all();
            app_key(KEY_HELP);
            poll_all();
            snprintf(what, sizeof what, "%s: HELP with Local Lockout", names[intel]);
            check_value(m.gpib_remote, 1, what);
            machine_gpib_set_lockout(&m, false);
            poll_all();
            app_key(KEY_HELP);
            poll_all();
            snprintf(what, sizeof what, "%s: HELP returns to local, round %d", names[intel], round + 1);
            check_value(gpib_front_panel_key(KEY_TX), 1, what);
            check_row_has(16, "rem", 0, what);
        }
    }
    m.gpib_8291a = false;
    app_init();
    poll_all();
}

/* The self test runs at the level that the generator has outside it: with the frequency response correction. The
 * generator of the model is flat, so here the correction shows as it is, as far as the DAC of the model follows the
 * level table. */
static void test_selftest_corrected(void)
{
    double mw[3] = {1.0, 1.0, 1.0};
    char text[SELFTEST_TEXT_SIZE], what[48];

    power_on_realtime(5);
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = 0;
    erase_response_table();
    run_us(300000);
    gpib_send_line("FNFA1000,50,20000,-100,100000,-50FW3");
    check_value(response_status(), RESPONSE_ACTIVE, "self test: with a table");
    start_selftest();
    for (int i = 0; i < 40; i++) {
        selftest_result_text(7, text); /* 2.2 */
        if (strstr(text, "PASSED"))
            break;
        run_us(1000000);
    }
    for (uint8_t i = 0; i < 3; i++) {
        snprintf(what, sizeof what, "self test 2.%u with a table", i);
        selftest_result_text((uint8_t)(5u + i), text);
        check_value(sscanf(text, "2.%*c PASSED %lfmW", &mw[i]), 1, what);
    }
    check_near(10.0 * log10(mw[1] / mw[0]), 0.0, 0.05, "self test, 849 against 300 MHz: outside the table");
    check_near(10.0 * log10(mw[2] / mw[0]), -1.0, 0.3, "self test, 20 against 300 MHz: corrected");
    erase_response_table();
    end_realtime();
}

/* The watchdog of the board has started the firmware: the default settings with a notice, and not the last session,
 * which may have the RF level up or be what the firmware hung on. */
static void test_restart_after_a_hang(void)
{
    uint8_t *novram = &m.io[0xEC00 - IO_BASE];
    instrument_settings s = {0};

    m.eeprom[0x6BB] = 0;
    m.eeprom[0x693] = 1; /* STORE FUNCTION set to RECALL */
    s.rf_hz = 145500000u;
    s.level_unit = LEVEL_UNIT_DBM;
    s.level_tenths = -200;
    s.mod_kind = 2u;
    s.af_level = 1000;
    s.deviation = 15000u;
    settings_to_image(&s, novram);
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_LEVEL), "-20.0dBm", "RF level after power-on with RECALL");
    check_row_has(10, "restarted", 0, "no notice after power-on");

    restarted_after_hang = 1;
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_LEVEL), "-100.0dBm", "RF level after a hang");
    check_text(readings_get(READING_GEN_FREQ), "300.00000MHz", "RF frequency after a hang");
    check_row(10, "restarted after the firmware hung", "notice after a hang");
    PRESS(KEY_TX, KEY_RX);
    poll_all();
    check_row_has(10, "restarted", 0, "no notice any more after a change of the test");

    restarted_after_hang = 0;
    m.eeprom[0x693] = 0;
    app_init();
    poll_all();
}

/* Before the firmware starts again on request, too, the outputs are at their lowest. The screen stays. */
static void test_silence_before_a_restart(void)
{
    app_init();
    PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_MINUS, KEY_2, KEY_0, KEY_DBM);
    poll_all();
    check_value(m.io[REG_ATTEN - IO_BASE] & 0xE0, 0, "no attenuator at -20 dBm");
    app_silence();
    screen_flush_all();
    check_value(m.io[REG_ATTEN - IO_BASE] & 0xE0, 0xE0, "attenuators before a restart");
    check_value(m.io[REG_SYNTH_DATA - IO_BASE] & 0x80, 0, "fourth pad before a restart");
    check_value(m.io[REG_LEVEL_DAC_LOW - IO_BASE] & 0x0F, 7, "modulation output before a restart");
    check_value(m.io[REG_AF_RANGE_DAC - IO_BASE], 0, "AF generator output before a restart");
    check_row(0, "RECEIVER TEST", "screen before a restart");
    app_init();
    poll_all();
}

/* A GPIB line runs in one pass of the main loop. This one takes longer than the pass may, but no command in it does. */
static void test_signs_of_life_in_a_long_line(void)
{
    char line[128] = "";
    uint64_t start;

    power_on_realtime(1);
    machine_gpib_set_remote(&m, true);
    for (int i = 0; i < 31; i++)
        strcat(line, "TXRX");
    run_us(100000);
    longest_gap = 0;
    machine_gpib_send(&m, line);
    start = m.cpu.cycles;
    run_us(8000000);
    printf("note: long line, longest gap %.3f s, %.3f s\n", (double)longest_gap / MACHINE_CPU_HZ, (double)(m.cpu.cycles - start) / MACHINE_CPU_HZ);
    check_value(longest_gap < ticks(500000), 1, "signs of life within a long GPIB line");
    end_realtime();
}

/* Switched off in a STORE, after any number of its writes: the slot then gives the settings of before, the new ones or
 * none, and never a mixture. */
static void test_store_cut_short(void)
{
    static uint8_t saved[sizeof m.eeprom], before[sizeof m.eeprom];
    uint8_t old_image[SETTINGS_IMAGE_SIZE], new_image[SETTINGS_IMAGE_SIZE], image[SETTINGS_IMAGE_SIZE];
    uint8_t *slot = &m.eeprom[4u * 45u];
    instrument_settings old, new, s = {0};
    int counts[4] = {0}, done = 0;

    memcpy(saved, m.eeprom, sizeof saved);
    m.eeprom[PARAM_STORE_DISABLE - 0xF000u] = 0;
    app_init();
    poll_all();
    app_get_settings(&old);
    new = old;
    new.rf_hz = 987654320u;
    new.level_tenths = -733;
    new.deviation = 24000u;
    new.transmit = 1u;
    settings_store(5, &new);
    check_value(settings_recall(5, &s), 1, "RECALL of the new settings");
    settings_to_image(&s, new_image);
    settings_store(5, &old);
    check_value(settings_recall(5, &s), 1, "RECALL of the old settings");
    settings_to_image(&s, old_image);
    memcpy(before, m.eeprom, sizeof before);

    for (int writes = 0; !done && writes < 60; writes++) {
        int kind = 0; /* none, old, new, mixture */

        memcpy(m.eeprom, before, sizeof before);
        eeprom_writes_left = writes;
        settings_store(5, &new);
        done = eeprom_writes_left > 0;
        eeprom_writes_left = -1;
        memset(&s, 0, sizeof s);
        if (settings_recall(5, &s)) {
            settings_to_image(&s, image);
            kind = !memcmp(image, old_image, sizeof image) ? 1 : !memcmp(image, new_image, sizeof image) ? 2 : 3;
        }
        counts[kind]++;
        if (kind == 3 && counts[3] == 1)
            printf("FAIL: a mixture of settings after %d bytes of a STORE\n", writes);
    }
    failures += counts[3];
    printf("note: STORE cut short: %d times none, %d old, %d new\n", counts[0], counts[1], counts[2]);
    check_value(done, 1, "the STORE is finished in the end");
    check_value(counts[1], 1, "old settings: only before the first write");
    check_value(counts[2], 2, "new settings: after the last write");

    /* From the keys: nothing changes, the prompt closes as always, and the next STORE is a good one again. */
    app_set_settings(&new);
    PRESS(KEY_STORE, KEY_0);
    memcpy(m.eeprom, before, sizeof before);
    eeprom_writes_left = 2;
    PRESS(KEY_5);
    eeprom_writes_left = -1;
    app_set_settings(&old);
    PRESS(KEY_RECALL, KEY_0, KEY_5);
    poll_all();
    check_value(app_is_transmit(), 0, "RECALL after a STORE cut short changes nothing");
    check_value(app_menu_open(), 0, "no menu after it");
    check_row_has(0, "RECALL", 0, "prompt closed after a STORE cut short");
    app_set_settings(&new);
    PRESS(KEY_STORE, KEY_0, KEY_5);
    app_set_settings(&old);
    PRESS(KEY_RECALL, KEY_0, KEY_5);
    poll_all();
    check_value(app_is_transmit(), 1, "RECALL after the next STORE");

    /* An empty slot. */
    app_set_settings(&old);
    memset(slot, 0xFF, 45);
    PRESS(KEY_RECALL, KEY_0, KEY_5);
    poll_all();
    check_value(app_is_transmit() || app_is_duplex(), 0, "RECALL of an empty slot changes nothing");

    memcpy(m.eeprom, saved, sizeof saved);
    app_init();
    poll_all();
}

/* SELECT in the transmitter test goes to the other socket, here one without a signal. The power of before stays until
 * the first conversion there. The conversion that ran, read in the new range, gave a power that was at neither socket. */
static void test_power_after_select(void)
{
    static const struct { double mw; uint8_t bnc; const char *power; } signals[] = {{5000.0, 0, "5.0W"}, {100.0, 1, "100mW"}};

    for (size_t k = 0; k < sizeof signals / sizeof *signals; k++) {
        for (uint32_t seed = 1; seed <= 16; seed++) {
            char wrong[24] = "", what[80];
            int gone_ms = -1;

            power_on_realtime(seed);
            machine_set_noise(&m, 5.0);
            machine_set_rf_input(&m, 145500000u, signals[k].mw, signals[k].bnc);
            machine_set_rf_modulation(&m, 3.0, 1000.0);
            rt_key(KEY_TX);
            if ((app_input_select() == 0) != signals[k].bnc)
                rt_key(KEY_SELECT);
            run_us(5000000u + seed * 10000u); /* another place in the cycle of the measurements */
            snprintf(what, sizeof what, "%s, seed %u", signals[k].bnc ? "BNC to N" : "N to BNC", (unsigned)seed);
            check_text(readings_get(READING_POWER), signals[k].power, what);
            app_key(KEY_SELECT);
            check_text(readings_get(READING_MOD_LEVEL), "", "no deviation of the other socket after SELECT");
            for (int ms = 1; ms <= 500; ms++) {
                const char *text = readings_get(READING_POWER);

                run_us(1000);
                if (!strcmp(text, signals[k].power))
                    continue;
                if (atof(text) == 0.0)
                    gone_ms = gone_ms < 0 ? ms : gone_ms;
                else if (!*wrong)
                    snprintf(wrong, sizeof wrong, "%s", text);
            }
            check_text(wrong, "", what);
            check_value(gone_ms > 0 && gone_ms <= 150, 1, "the power of the new socket after 150 ms");
            end_realtime();
        }
    }
}

/* The same transmitter at both sockets, much weaker at the new one: neither the noise that there is while the pad is
 * still in nor a count from the change of the socket is shown. */
static void test_readings_after_select(void)
{
    for (uint32_t seed = 1; seed <= 6; seed++) {
        char wrong_level[32] = "", wrong_freq[32] = "", what[48];

        power_on_realtime(seed);
        machine_set_noise(&m, 12.0);
        machine_set_rf_input(&m, 145500000u, 5000.0, false);
        machine_set_rf_modulation(&m, 3.0, 1000.0);
        rt_key(KEY_TX);
        if (app_input_select() == 0)
            rt_key(KEY_SELECT);
        run_us(5000000u + seed * 23000u);
        check_text(readings_get(READING_MOD_LEVEL), "3.00kHz", "deviation of the strong signal at N");
        machine_set_rf_input(&m, 145500000u, 0.05, true);
        machine_set_rf_modulation(&m, 3.0, 1000.0);
        app_key(KEY_SELECT);
        for (int ms = 0; ms < 2000; ms++) {
            const char *level = readings_get(READING_MOD_LEVEL), *freq = readings_get(READING_RF_COUNTER);

            run_us(1000);
            if (*level && (atof(level) < 2.8 || atof(level) > 3.3) && !*wrong_level)
                snprintf(wrong_level, sizeof wrong_level, "%s after %d ms", level, ms);
            if (fabs(atof(freq) - 145.5) > 0.0001 && !*wrong_freq)
                snprintf(wrong_freq, sizeof wrong_freq, "%s after %d ms", freq, ms);
        }
        snprintf(what, sizeof what, "SELECT to a weak signal, seed %u", (unsigned)seed);
        check_text(wrong_level, "", what);
        check_text(wrong_freq, "", what);
        check_value(*readings_get(READING_MOD_LEVEL) != 0, 1, what);
        end_realtime();
    }
}

/* DUPLEX: what AF INPUT has does not show in the transmitter's deviation. The peak detectors must stay off until the
 * change from AF INPUT to the demodulator is over, or they hold the jump that it gives. */
static void test_duplex_deviation_beside_af_input(void)
{
    static const struct { double khz, low, high; } deviations[] = {{0.0, 0.0, 0.05}, {1.0, 0.95, 1.05}, {3.0, 2.9, 3.1}};
    static const double volts[] = {0.005, 0.5, 1.7};

    for (size_t d = 0; d < sizeof deviations / sizeof *deviations; d++) {
        power_on_realtime(3);
        machine_set_noise(&m, 5.0);
        machine_set_af_input(&m, volts[0], 1000.0, 40.0);
        machine_set_rf_input(&m, 145500000u, 20.0, false);
        machine_set_rf_modulation(&m, deviations[d].khz, 400.0);
        rt_key(KEY_DUPLEX);
        run_us(6000000);
        for (size_t v = 0; v < sizeof volts / sizeof *volts; v++) {
            char what[80];
            double shown;

            machine_set_af_input(&m, volts[v], 1000.0, 40.0);
            run_us(6000000); /* the detectors fall slowly */
            shown = reading_value(READING_MOD_LEVEL) / 1000.0;
            snprintf(what, sizeof what, "DUPLEX, deviation %.0f kHz, %.3f V at AF INPUT: %s", deviations[d].khz, volts[v],
                     readings_get(READING_MOD_LEVEL));
            check_value(shown >= deviations[d].low && shown <= deviations[d].high, 1, what);
        }
        end_realtime();
    }
}

int main(int argc, char **argv)
{
    machine_init(&m);
    memset(store, 0xFF, sizeof store);
    if (argc == 5 && !strcmp(argv[1], "level")) {
        if (!machine_load(argv[4], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        level_set((int16_t)atoi(argv[2]), (uint8_t)atoi(argv[3]));
        printf("E017=%02X E01A=%02X E01B=%02X E001=%02X\n", m.io[REG_ATTEN - IO_BASE],
               m.io[REG_LEVEL_DAC_LOW - IO_BASE], m.io[REG_LEVEL_DAC_HIGH - IO_BASE],
               m.io[REG_SYNTH_DATA - IO_BASE]);
        return 0;
    }
    if (argc == 6 && !strcmp(argv[1], "meter")) {
        /* Applies a voltmeter input, runs the measurement and prints the reading rows. */
        char rows[SCREEN_ROWS][LINE_SIZE];
        if (!machine_load(argv[4], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        m.af_model = true;
        m.af_volts = atof(argv[2]);
        m.af_notch_volts = atof(argv[3]);
        m.status_in = 0x04;
        app_init();
        if (atoi(argv[5]))
            app_key(KEY_MOD_ON_OFF);
        for (int i = 0; i < 2000; i++)
            app_poll();
        FILE *tmp = tmpfile();
        machine_print_screen(&m, tmp);
        rewind(tmp);
        read_screen_lines(tmp, rows, SCREEN_ROWS);
        fclose(tmp);
        uint8_t values[4];
        meter_debug(values);
        printf("%s\n%s\nDBG %02X %02X %02X %02X\n", rows[11], rows[13], values[0], values[1], values[2], values[3]);
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "afreq")) {
        /* Feeds a period count, varied by one so that each sample differs, and prints the reading. */
        int status = atoi(argv[2]), period = atoi(argv[3]);
        char rows[SCREEN_ROWS][LINE_SIZE];
        if (!machine_load(argv[4], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        m.status_in = (uint8_t)(0x04 | status);
        app_init();
        for (int i = 0; i < 20000; i++) {
            m.timer_hold[3] = (uint16_t)(period + (i / 11) % 2);
            app_poll();
        }
        FILE *tmp = tmpfile();
        machine_print_screen(&m, tmp);
        rewind(tmp);
        read_screen_lines(tmp, rows, SCREEN_ROWS);
        fclose(tmp);
        printf("%s\n", rows[11]);
        return 0;
    }
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "script"))
        return play_script(argv[2], argc == 4 ? argv[3] : NULL);
    if (argc >= 5 && !strcmp(argv[1], "modes")) {
        /* Applies an input, presses keys with measurements in between, prints the second reading. */
        char rows[SCREEN_ROWS][LINE_SIZE];
        if (!machine_load(argv[4], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        m.af_model = true;
        m.af_volts = atof(argv[2]);
        m.af_notch_volts = atof(argv[3]);
        m.status_in = 0x04;
        app_init();
        for (int i = 0; i < 3000; i++)
            app_poll();
        for (int i = 5; i + 1 < argc; i += 2) {
            app_key(KEY_CODE(atoi(argv[i]), atoi(argv[i + 1])));
            for (int j = 0; j < 3000; j++)
                app_poll();
        }
        FILE *tmp = tmpfile();
        machine_print_screen(&m, tmp);
        rewind(tmp);
        read_screen_lines(tmp, rows, SCREEN_ROWS);
        fclose(tmp);
        printf("E03B=%02X E03E=%02X\n", m.io[0xE03B - IO_BASE], m.io[0xE03E - IO_BASE] & 0x04);
        for (int r = 11; r <= 19; r += 2)
            printf("%s\n", rows[r]);
        printf("E03D=%02X E03E=%02X\n", m.io[0xE03D - IO_BASE], m.io[0xE03E - IO_BASE]);
        screen_flush_all();
        for (int row = 13; row < SCREEN_ROWS; row++) {
            printf("%2d|", row);
            for (int col = 0; col < SCREEN_COLS; col++)
                printf("%02X", m.screen[row][col]);
            printf("\n");
        }
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "keys")) {
        /* Presses the keys given as row and column pairs and prints the AF switching state. */
        char rows[SCREEN_ROWS][LINE_SIZE];
        if (!machine_load(argv[2], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        app_init();
        for (int i = 3; i + 1 < argc; i += 2)
            app_key(KEY_CODE(atoi(argv[i]), atoi(argv[i + 1])));
        FILE *tmp = tmpfile();
        machine_print_screen(&m, tmp);
        rewind(tmp);
        read_screen_lines(tmp, rows, SCREEN_ROWS);
        fclose(tmp);
        printf("E03B=%02X E03E=%02X\n%s\n%s\n", m.io[0xE03B - IO_BASE], m.io[0xE03E - IO_BASE], rows[13], rows[15]);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "sweep")) {
        /* Reads "V VN" lines, measures each and prints the bar chart rows as character codes. */
        char input[64];
        double volts, notch;
        if (!machine_load(argv[2], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        m.af_model = true;
        m.status_in = 0x04;
        m.af_volts = 1.0;
        m.af_notch_volts = 0.1;
        app_init();
        while (fgets(input, sizeof input, stdin) && sscanf(input, "%lf %lf", &volts, &notch) == 2) {
            m.af_volts = volts;
            m.af_notch_volts = notch;
            for (int i = 0; i < 2000; i++)
                app_poll();
            screen_flush_all();
            for (int row = 11; row < SCREEN_ROWS; row++) {
                printf("%2d|", row);
                for (int col = 0; col < SCREEN_COLS; col++)
                    printf("%02X", m.screen[row][col]);
                printf("\n");
            }
            uint8_t values[4];
            meter_debug(values);
            }
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "regs")) {
        /* Replays a scenario with the real EEPROM and prints the final control registers. */
        static const uint16_t list[] = {0xE010, 0xE011, 0xE012, 0xE013, 0xE015, 0xE016, 0xE018, 0xE019, 0xE01A};
        char line[128];
        FILE *script = fopen(argv[2], "r");
        if (!script || !machine_load(argv[3], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot open scenario or EEPROM image");
            return 1;
        }
        app_init();
        while (fgets(line, sizeof line, script)) {
            int a, b;
            if (sscanf(line, "key %d %d", &a, &b) == 2)
                app_key(KEY_CODE(a, b));
            else if (sscanf(line, "knob %d", &a) == 1)
                app_knob((int8_t)a);
        }
        fclose(script);
        for (size_t i = 0; i < sizeof list / sizeof list[0]; i++)
            printf("%04X=%02X ", list[i], m.io[list[i] - IO_BASE]);
        printf("\n");
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "track")) {
        if (!machine_load(argv[3], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        synth_set_frequency(strtol(argv[2], NULL, 10));
        printf("E016=%02X E018=%02X E019=%02X\n", m.io[REG_ROUTING - IO_BASE],
               m.io[REG_MOD_TRACKING - IO_BASE], m.io[REG_IF_CORRECTION - IO_BASE]);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "synth")) {
        log_synth = 1;
        synth_set_frequency(strtol(argv[2], NULL, 10));
        printf("\n");
        return 0;
    }
    test_keys();
    test_nonvolatile_ranges();
    m.status_in = 0x04;
    app_init();
    if (argc == 3)
        replay(argv[1], argv[2]);
    else {
        test_mod_presets();
        test_leds();
        test_af_attenuator();
        test_power_on_recall();
        test_damaged_last_session();
        test_power_on_help();
        test_help_version();
        test_band_and_s_steps();
        test_ssb();
        test_attenuator_order();
        test_level_after_direct_writes();
        test_no_level_peaks();
        test_sensitivity_search();
        test_sensitivity_search_gpib();
        test_af_default();
        test_af_level_knob();
        test_level_entry_errors();
        test_gpib_limits();
        test_screen_wait_without_sync();
        test_eeprom_writes_only_changes();
        test_restore_screen();
        test_device_clear_in_menus();
        test_settings_wait_for_menu();
        test_mod_reading_after_demodulator_change();
        test_no_indicators_over_menus();
        test_serial();
        test_serial_opened_during_bus_line();
        test_parse_entry();
        test_typed_values();
        test_sat_entry();
        test_scope_scale_ranges();
        test_firmware_update();
        test_power_on_boot_loader();
        test_model_adc();
        test_model_settling();
        test_model_rf_counter();
        test_model_gate_restart();
        test_model_gate_whole_start();
        test_model_dividers();
        test_model_receiver();
        test_model_receiver_moves();
        test_model_peak_detectors();
        test_model_loop();
        test_model_af_generator();
        test_model_af_counter();
        test_model_keys();
        test_realtime_clock();
        test_realtime_firmware();
        test_adc_waits();
        test_transmitter_waits();
        test_duplex_deviation();
        test_rf_counter_waits();
        test_adc_reserve();
        test_selftest_results();
        test_tx_freq_group();
        test_rx_equals_tx();
        test_rx_equals_tx_duplex();
        test_shared_socket();
        test_transmitter_settings_kept();
        test_rf_generator();
        test_rf_generator_recovers();
        test_af_generator();
        test_af_output_at_power_on();
        test_level_with_generators();
        test_key_polling();
        test_key_contacts_that_open();
        test_key_debug_messages();
        test_power_on_key_unclear();
        test_af_counter_time();
        test_af_counter_after_pauses();
        test_af_counter_beside_sinad();
        test_even_tone_beside_sinad();
        test_even_tone_with_scope();
        test_no_signal();
        test_field_at_the_edge();
        test_tones_by_length();
        test_tones_of_25_ms();
        test_tones_disturbed();
        test_long_tone();
        test_screen_sends_changes_only();
        test_screen_heals();
        test_screen_sent_in_parts();
        test_help_shack();
        test_screen_before_overload_wait();
        test_overload_tone_pitch();
        test_rf_gate_after_relays();
        test_screen_output_off();
        test_knob_steps_at_once();
        test_knob_steps_set_hardware_once();
        test_knob_steps_no_level_peaks();
        test_knob_steps_in_menus();
        test_knob_steps_counted_for_gpib();
        test_knob_follows_the_turn();
        test_response_none();
        test_response_table();
        test_level_after_pd_emf();
        test_duplex_volts_after_steps();
        test_af_input_of_each_test();
        test_duplex_mod_freq();
        test_modulation_switch_of_each_test();
        test_duplex_after_recall();
        test_duplex_follows_soon();
        test_duplex_first_frequency();
    test_rf_counter_lines();
    test_gpib_input_select();
        test_sn_beside_calling_tones();
        test_readings_after_changes();
        test_readings_of_a_weak_transmitter();
        test_modulation_after_retuning();
        test_modulation_without_a_signal();
        test_selftest_while_the_receiver_moves();
        test_modulation_beside_an_unsteady_counter();
        test_one_reading_moves_no_receiver();
        test_duplex_keeps_its_receiver();
        test_gpib_several_answers();
        test_gpib_released();
        test_gpib_return_to_local();
        test_selftest_corrected();
        test_restart_after_a_hang();
        test_silence_before_a_restart();
        test_signs_of_life_in_a_long_line();
        test_store_cut_short();
        test_power_after_select();
        test_readings_after_select();
        test_duplex_deviation_beside_af_input();
        test_no_signal_from_other_test();
        test_readings_after_redraw();
        test_rf_resolution();
        test_level_after_selftest();
        test_refused_writes();
        test_n_pad();
    }
    puts(failures ? "firmware tests FAILED" : "firmware tests passed");
    return failures != 0;
}
