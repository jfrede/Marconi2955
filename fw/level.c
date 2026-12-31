#include "level.h"

#include "level_table.h"
#include "hal.h"
#include "params.h"
#include "regs.h"
#include "response.h"
#include "synth.h"

#define CAL_STEP_OFFSET 0xF700u /* EEPROM: table offset for each 10 dB step */
#define CAL_DB_TRIM 0xF70Cu     /* EEPROM: signed DAC trim for each 1 dB position */
#define CAL_N_PAD 0xF694u       /* EEPROM: what the pad of the N socket really takes off, 0.1 dB. Not in the original */
#define CAL_N_PAD_MIN 170u      /* anything else, such as 0 or FF, counts as not calibrated: 20 dB */
#define CAL_N_PAD_MAX 230u

#define N_SOCKET_PAD 200 /* 20 dB, in 0.1 dB units */
#define BNC_SOCKET_PAD 0
#define ONE_PORT_LOSS_TENTHS_DB 260 /* the signal path to the shared socket */
#define LAST_STEP 12             /* the bottom of the range uses the end of the previous step */
#define ATTENUATION_MAX (LAST_STEP * 100)
#define END_OF_STEP_DB 10
#define ATTENUATION_PARKED 1000  /* the transmitter and audio tests: -100 dBm without a socket pad */

#define ATTEN_BNC_SOCKET 0x10u   /* REG_ATTEN: RF socket selection */
#define ATTEN_AF_PLL_STROBE 0x04u /* REG_ATTEN: takes a word over into the PLL of the AF generator */
#define ATTEN_AF_RANGE 0x03u     /* REG_ATTEN: range of the AF generator's count */
#define ATTEN_RANGE_BIT 0x08u    /* power measurement range while transmitting */
#define ATTEN_PADS 0xE0u         /* REG_ATTEN: three pads, 40, 40 and 20 dB */
#define PAD_10DB 0x10u           /* in a step pattern: the 10 dB pad, on the synthesizer register */
#define PAD_10DB_OUT 0x80u       /* REG_SYNTH_DATA: that pad is out */
#define DAC_LOW_BITS 0xC0u       /* REG_LEVEL_DAC_LOW: the part that belongs to the DAC */
#define ALL_PADS (ATTEN_PADS | PAD_10DB)

/*
 * Timing of the original, from its delay loops at 2.5 MHz: each pad gets about 1.4 ms before the
 * next one switches, and after a change that switched any pad the firmware waits another 35 ms.
 * Ours waits longer before anything raises the level, so that the pads are in by then, whichever attenuator is
 * fitted:
 * - 7 ms when the 10 dB pad goes in, and when the socket switch moves. Both are relays that may take 6 ms to
 *   operate (Teledyne 172); measured, the 10 dB pad is in after 1.9 ms and quiet after 2.9 ms.
 * - 35 ms when a pad of REG_ATTEN goes in, as long as the original waits after the whole change. The attenuator the
 *   instrument was built with has latching push-pull actuators. Measured on one of them, the 20 dB pad is in after 10
 *   to 17 ms and the first 40 dB pad after 12 to 24 ms, slowest after a long rest.
 * With 1.4 ms, pads that take longer than about 4 ms let the output pass up to 19 dB above both levels. A
 * solid-state attenuator would not need the 35 ms.
 * At power-on the three pads of REG_ATTEN are out for about 20 ms before all go in, probably to bring the latching
 * actuators into a known state. So it stays, but with the DAC at zero first: the original leaves the DAC as it was. The
 * original does it on a device clear too. We do not: the DAC takes off only about 33 dB, so a
 * receiver at the socket would get a far higher level than the one before and the one after.
 */
#define PAD_SETTLE_US 1400u
#define RELAY_SETTLE_US 7000u
#define PADS_SETTLED_MS 35u
#define PADS_OUT_AT_START_MS 20u

/* Attenuator pattern for each 10 dB step. Bits 7-5 go to REG_ATTEN, bit 4 is the fourth pad. */
static const uint8_t step_pattern[] = {
    0x00, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0xC0, 0xD0, 0xE0, 0xF0, 0xF0,
};

static uint8_t dac_low_bits;
static uint8_t output_mode = 4;
static uint8_t step_position;
static uint8_t range_bit = ATTEN_RANGE_BIT;
static uint8_t af_range = LEVEL_AF_RANGE_TENTHS;
static uint8_t current_step = LAST_STEP;
static uint8_t entered; /* the change in hand is a typed value */
static uint8_t pads_switched;
/* What the registers hold, see read_back. */
static uint8_t atten_value = ATTEN_PADS; /* REG_ATTEN without the power range bit */
static uint8_t atten_written;   /* REG_ATTEN */
static uint8_t pads = ALL_PADS; /* the step pattern switched now */
static uint16_t dac_now;        /* the fine level DAC */
static uint8_t one_port;
static int16_t external_attenuator[2]; /* 0.1 dB: N socket, BNC socket */

/*
 * The level asked for last, so that it can be set again with another frequency response correction:
 * after a change of the generator's frequency, or of the table. The parked and the lowest level
 * have no correction.
 */
enum { REQUEST_UNCORRECTED, REQUEST_SOCKET, REQUEST_ONE_PORT, REQUEST_SELF_TEST };
static uint8_t request_kind;
static int16_t request_tenths_dbm;
static int16_t request_attenuation; /* the self test's */
static uint8_t request_bnc;
static int32_t generator_freq_10hz;
static int16_t correction_applied; /* the frequency response alone, 0.01 dB */

/* In one-port duplex the generator's path leaves this switch alone. */
static uint8_t active_range_bit(void)
{
    return one_port ? 0u : range_bit;
}

static void write_dac_low(void)
{
    hal_write(REG_LEVEL_DAC_LOW, (uint8_t)(dac_low_bits | output_mode));
}

/*
 * Every level change starts from what the registers hold, not from what this file wrote last: the
 * register menu, the calibration data menu and the GPIB command PO write them too. A register that
 * was never written counts as if it gave the highest level.
 */
static void read_back(void)
{
    uint8_t synth = PAD_10DB_OUT, dac_low = DAC_LOW_BITS, dac_high = 0xFFu;

    atten_written = 0;
    hal_last_written(REG_ATTEN, &atten_written);
    hal_last_written(REG_SYNTH_DATA, &synth);
    hal_last_written(REG_LEVEL_DAC_LOW, &dac_low);
    hal_last_written(REG_LEVEL_DAC_HIGH, &dac_high);
    atten_value = (uint8_t)(atten_written & ~ATTEN_RANGE_BIT);
    pads = (uint8_t)((atten_written & ATTEN_PADS) | (synth & PAD_10DB_OUT ? 0u : PAD_10DB));
    dac_now = (uint16_t)((dac_high << 8) | (dac_low & DAC_LOW_BITS));
}

static void write_atten(void)
{
    atten_written = (uint8_t)(atten_value | active_range_bit());
    hal_write(REG_ATTEN, atten_written);
}

void level_set_power_range_bit(uint8_t on)
{
    range_bit = on ? ATTEN_RANGE_BIT : 0;
    write_atten();
}

/* The bits that belong to the AF generator. The rest of the register stays as it was written last, by
 * whatever wrote it, so the output level and the sockets do not move. */
static void write_af_bits(uint8_t bits)
{
    uint8_t last = atten_value; /* all pads in, if nothing was written yet */
    uint8_t written = hal_last_written(REG_ATTEN, &last);
    uint8_t value = (uint8_t)((last & ~(ATTEN_AF_PLL_STROBE | ATTEN_AF_RANGE)) | bits);

    if (written && value == last)
        return;
    atten_written = value;
    hal_write(REG_ATTEN, value);
}

void level_strobe_af_pll(void)
{
    write_af_bits((uint8_t)(ATTEN_AF_PLL_STROBE | af_range));
    write_af_bits(af_range);
}

void level_set_af_range(uint8_t range)
{
    af_range = range;
    atten_value = (uint8_t)((atten_value & ~ATTEN_AF_RANGE) | range);
    write_af_bits(range);
}

void level_init(void)
{
    dac_low_bits = 0;
    write_dac_low();
    hal_write(REG_LEVEL_DAC_HIGH, 0);
    synth_set_aux(0); /* the 10 dB pad in */
    hal_delay_us(RELAY_SETTLE_US);
    atten_value &= (uint8_t)~ATTEN_PADS;
    write_atten();
    hal_delay_ms(PADS_OUT_AT_START_MS);
    atten_value |= ATTEN_PADS;
    write_atten();
    hal_delay_ms(PADS_SETTLED_MS);
    current_step = LAST_STEP;
    entered = 0;
}

void level_entered(void)
{
    entered = 1;
}

uint8_t level_step_position(void)
{
    return step_position;
}

void level_set_output_mode(uint8_t mode)
{
    output_mode = mode;
    write_dac_low();
}

static void set_attenuation(int16_t attenuation, uint8_t socket_bits, int16_t correction);

int16_t level_socket_loss(uint8_t bnc)
{
    return (int16_t)((bnc ? BNC_SOCKET_PAD : N_SOCKET_PAD) + external_attenuator[bnc ? 1 : 0]);
}

int16_t level_external_attenuator(uint8_t bnc)
{
    return external_attenuator[bnc ? 1 : 0];
}

uint8_t level_external_valid(int16_t tenths_db)
{
    return tenths_db >= 0 && tenths_db <= LEVEL_EXTERNAL_MAX;
}

void level_store_external_attenuator(uint8_t bnc, int16_t tenths_db)
{
    uint16_t address = bnc ? PARAM_EXT_ATTEN_BNC : PARAM_EXT_ATTEN_N;

    param_set_word(address, (uint16_t)tenths_db);
    external_attenuator[bnc ? 1 : 0] = tenths_db;
}

static int16_t stored_external(uint16_t address)
{
    int16_t value = (int16_t)param_get_word(address);

    return level_external_valid(value) ? value : 0; /* other instruments may hold anything here */
}

void level_load_external_attenuators(void)
{
    external_attenuator[0] = stored_external(PARAM_EXT_ATTEN_N);
    external_attenuator[1] = stored_external(PARAM_EXT_ATTEN_BNC);
}

void level_set_parked(uint8_t bnc)
{
    one_port = 0;
    request_kind = REQUEST_UNCORRECTED;
    set_attenuation(ATTENUATION_PARKED, (uint8_t)((bnc ? ATTEN_BNC_SOCKET : 0) | af_range), 0);
}

/*
 * How much the generator has to be raised at the N socket, in 0.01 dB, because its pad takes off more than 20 dB. Only
 * for the generator: the calibration of the power meter contains the pad already. The level range stays the one for
 * 20 dB, so with a pad of 20.5 dB the top 0.5 dB of it give the same level.
 */
static int16_t n_pad_correction(void)
{
    uint8_t pad = hal_read(CAL_N_PAD);

    if (pad < CAL_N_PAD_MIN || pad > CAL_N_PAD_MAX)
        return 0;
    return (int16_t)(((int16_t)pad - N_SOCKET_PAD) * 10);
}

void level_set(int16_t tenths_dbm, uint8_t bnc)
{
    one_port = 0;
    request_kind = REQUEST_SOCKET;
    request_tenths_dbm = tenths_dbm;
    request_bnc = bnc;
    correction_applied = response_correction(generator_freq_10hz);
    set_attenuation((int16_t)(-tenths_dbm - level_socket_loss(bnc)),
                    (uint8_t)((bnc ? ATTEN_BNC_SOCKET : 0) | af_range),
                    (int16_t)(correction_applied + (bnc ? 0 : n_pad_correction())));
}

void level_set_one_port(int16_t tenths_dbm)
{
    one_port = 1;
    request_kind = REQUEST_ONE_PORT;
    request_tenths_dbm = tenths_dbm;
    correction_applied = response_correction(generator_freq_10hz);
    /* The splitter sits behind the same pad. */
    set_attenuation((int16_t)(-tenths_dbm - ONE_PORT_LOSS_TENTHS_DB - external_attenuator[0]), af_range,
                    (int16_t)(correction_applied + n_pad_correction()));
}

void level_set_self_test(int16_t attenuation)
{
    one_port = 1;
    request_kind = REQUEST_SELF_TEST;
    request_attenuation = attenuation;
    correction_applied = response_correction(generator_freq_10hz);
    set_attenuation(attenuation, af_range, correction_applied);
}

void level_set_lowest(void)
{
    read_back();
    request_kind = REQUEST_UNCORRECTED;
    set_attenuation(ATTENUATION_MAX, (uint8_t)((atten_value & ATTEN_BNC_SOCKET) | af_range), 0);
}

void level_correction_changed(void)
{
    if (request_kind == REQUEST_UNCORRECTED || response_correction(generator_freq_10hz) == correction_applied)
        return;
    if (request_kind == REQUEST_SOCKET)
        level_set(request_tenths_dbm, request_bnc);
    else if (request_kind == REQUEST_ONE_PORT)
        level_set_one_port(request_tenths_dbm);
    else
        level_set_self_test(request_attenuation);
}

void level_set_frequency(int32_t freq_10hz)
{
    generator_freq_10hz = freq_10hz;
    level_correction_changed();
}

/* Switches the pads in mask one at a time, those of REG_ATTEN from bit 7 down, then the 10 dB pad,
 * each with time to settle. */
static void switch_pads(uint8_t mask, uint8_t in)
{
    for (uint8_t bit = 0x80u; bit & ATTEN_PADS; bit >>= 1) {
        if (!(mask & bit))
            continue;
        atten_value = in ? (uint8_t)(atten_value | bit) : (uint8_t)(atten_value & ~bit);
        write_atten();
        hal_delay_us(PAD_SETTLE_US);
        pads_switched = 1;
    }
    if (mask & PAD_10DB) {
        synth_set_aux(!in); /* the 10 dB pad is in with the bit low */
        hal_delay_us(in ? RELAY_SETTLE_US : PAD_SETTLE_US);
        pads_switched = 1;
    }
    pads = in ? (uint8_t)(pads | mask) : (uint8_t)(pads & ~mask);
}

static void write_dac(uint16_t dac)
{
    dac_low_bits = (uint8_t)(dac & DAC_LOW_BITS);
    write_dac_low();
    hal_write(REG_LEVEL_DAC_HIGH, (uint8_t)(dac >> 8));
    dac_now = dac;
}

/*
 * A change is split into what lowers the level, pads in and a smaller DAC value, and what raises
 * it, pads out and a larger DAC value. Lowering always comes first, then the socket switch, then
 * raising, so neither socket ever gets more than the higher of the old and the new level. Not as
 * in the original: it switches the socket first, and often raises before it lowers, which lets the
 * output pass far above both levels for a few milliseconds.
 */
static void lower_level(uint8_t pattern, uint16_t dac)
{
    uint8_t going_in = (uint8_t)(pattern & ~pads);

    switch_pads(going_in, 1);
    if (going_in & ATTEN_PADS)
        hal_delay_ms(PADS_SETTLED_MS); /* before anything raises the level */
    if (dac <= dac_now) /* the same value too: REG_LEVEL_DAC_LOW also holds the output mode */
        write_dac(dac);
}

static void raise_level(uint8_t pattern, uint16_t dac)
{
    switch_pads((uint8_t)(pads & ~pattern), 0);
    if (dac > dac_now)
        write_dac(dac);
}

/* Also writes a change of the range bit, which one port leaves alone. */
static void switch_socket(uint8_t socket_bits)
{
    uint8_t moved = (atten_value ^ socket_bits) & ATTEN_BNC_SOCKET;

    atten_value = (uint8_t)((atten_value & ATTEN_PADS) | socket_bits);
    if ((uint8_t)(atten_value | active_range_bit()) != atten_written)
        write_atten();
    if (moved)
        hal_delay_us(RELAY_SETTLE_US); /* before anything raises the level */
}

/*
 * attenuation in 0.1 dB; correction in 0.01 dB raises the level (frequency response, N socket's pad). The correction
 * moves the level as a change of the attenuation by as much would: it takes the steps and pads that
 * level has, so it never drives the fine DAC past the ends of its table, and a step boundary moves with
 * it instead of giving a jump. Between two entries of the table the DAC is interpolated. Without a
 * correction everything is as before.
 */
static void set_attenuation(int16_t attenuation, uint8_t socket_bits, int16_t correction)
{
    if (attenuation < 0)
        attenuation = 0;
    else if (attenuation > ATTENUATION_MAX)
        attenuation = ATTENUATION_MAX;

    int32_t fine = (int32_t)attenuation * 10 - correction; /* 0.01 dB */
    if (fine < 0)
        fine = 0;
    else if (fine > ATTENUATION_MAX * 10)
        fine = ATTENUATION_MAX * 10;

    uint8_t step = (uint8_t)(fine / 1000);
    uint8_t db = (uint8_t)(fine / 100 % 10);
    uint8_t tenths = (uint8_t)(fine / 10 % 10);
    uint8_t hundredths = (uint8_t)(fine % 10);

    /* Hysteresis: the first dB of the next step stays on the end of the step in use. Not for a
     * typed value. */
    if (!entered && step != 0 && db == 0 && current_step + 1u == step) {
        step--;
        db = END_OF_STEP_DB;
    }
    current_step = step;
    if (step == LAST_STEP)
        db = END_OF_STEP_DB;

    step_position = (uint8_t)(db * 10u + tenths);
    uint16_t index = (uint16_t)(step_position + hal_read((uint16_t)(CAL_STEP_OFFSET + step)));
    if (index >= LEVEL_TABLE_SIZE - 1u) {
        if (index >= LEVEL_TABLE_SIZE)
            index = LEVEL_TABLE_SIZE - 1; /* only possible with corrupt calibration data */
        hundredths = 0;
    }

    int8_t trim = (int8_t)hal_read((uint16_t)(CAL_DB_TRIM + db));
    uint16_t dac = (uint16_t)((uint16_t)level_table[index] << 8);
    if (hundredths) {
        /* Towards the next entry, in counts of the 10 bit DAC (64), rounded. */
        int16_t counts = (int16_t)(((int16_t)level_table[index + 1u] - (int16_t)level_table[index]) * 4 * hundredths);
        counts = (int16_t)(counts >= 0 ? (counts + 5) / 10 : (counts - 5) / 10);
        dac = (uint16_t)(dac + counts * 64);
    }
    dac = (uint16_t)(dac + (int16_t)trim * 64);

    uint8_t pattern = step_pattern[step];

    pads_switched = 0;
    read_back();
    lower_level(pattern, dac);
    switch_socket(socket_bits);
    raise_level(pattern, dac);
    entered = 0;
    if (pads_switched)
        hal_delay_ms(PADS_SETTLED_MS);
    synth_update_tracking();
}
