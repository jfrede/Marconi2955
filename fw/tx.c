#include "tx.h"

#include <math.h>
#include <string.h>

#include "adc.h"
#include "afcounter.h"
#include "app.h"
#include "bargraph.h"
#include "format.h"
#include "gpib.h"
#include "ham.h"
#include "hal.h"
#include "keys.h"
#include "params.h"
#include "level.h"
#include "meter.h"
#include "modulation.h"
#include "readings.h"
#include "regs.h"
#include "rfcounter.h"
#include "scope.h"
#include "screen.h"
#include "synth.h"

#define ENTRY_SIZE 13
#define POWER_RANGE_RELAYS 0x0Cu
#define RELAYS_SETTLE_US 20000u /* input relays switching: the RF counter waits this long */
#define UNIT_SIZE 4

#define VALUE_COL 11
#define VALUE_WIDTH 13
#define OFFSET_LABEL_COL 25
#define OFFSET_VALUE_COL 32
#define OFFSET_ROW 3
#define OFFSET_VALUE_WIDTH 8
#define BAND_COL 25    /* the amateur band beside the TX frequency, above OFFSET */
#define BAND_ROW 2
#define BAND_WIDTH 4
#define SIDEBAND_OFFSET 5 /* USB or LSB from VALUE_COL: three spaces after 0 %, one after 100 % */
#define FILTER_LABEL_COL 21
#define FILTER_VALUE_COL 28
#define FILTER_VALUE_WIDTH 10
#define FILTER_ROW 10
#define AF_LABEL_COL 3
#define AF_FREQ_ROW 12
#define AF_LEVEL_ROW 14
#define AF_FREQ_WIDTH 9
#define AF_INC_COL 20
#define AF_INC_FREQ_COL 24
#define AF_INC_LEVEL_COL 33
#define AF_INC_FREQ_WIDTH 9
#define AF_INC_LEVEL_WIDTH 7
#define AF_LEVEL_WIDTH 12

/* Bar charts. */
#define POWER_BAR_COL 4
#define POWER_SCALE_COL 1
#define AUDIO_FREQ_ROW 3u
#define AUDIO_LEVEL_ROW 5u
#define AUDIO_FREQ_LABEL_COL 7u
#define AUDIO_LEVEL_LABEL_COL 6u
#define AUDIO_COLON_COL 11u
#define AUDIO_VALUE_COL 13u
#define AUDIO_VALUE_WIDTH 10u
#define AUDIO_INC_COL 25u
#define AUDIO_INC_VALUE_COL 29u
#define AUDIO_INC_WIDTH 9u
#define AUDIO_ACCESSORY_COL 20u
#define AUDIO_TWO_TONE_COL 9u
#define AUDIO_TWO_TONE_ROW 7u
#define TWO_TONE_COL 5u
#define TWO_TONE_ROW 14u
#define EXT_MARK_COL 0u
#define EXT_MARK_ROW 4u
#define POWER_UNIT_COL 6
#define POWER_TITLE_COL 2
#define MOD_BAR_COL 16
#define MOD_NEG_BAR_COL 18
#define MOD_SCALE_COL 13
#define MOD_UNIT_COL 19
#define MOD_TITLE_COL 16
#define MOD_TITLE_PHASE "*M" /* the character set has a phi at the position of the asterisk */
#define DIST_BAR_COL 31
#define DIST_SCALE_COL 28
#define DIST_UNIT_COL 33
#define DIST_TITLE_COL 29
#define DIST_AREA_FIRST_COL 28u
#define DIST_AREA_LAST_COL 35u
#define DIST_LABEL_COL 4
#define DIST_LABEL_ROW 10
#define DIST_VALUE_WIDTH 9
#define BAR_TITLE_ROW 17
#define BAR_SIGN_ROW 23
#define BAR_ZERO_ROW 25
#define BAR_PLUS_COL 14
#define BAR_MINUS_COL 20
#define MOD_PEAK_LEFT_COL 12u
#define MOD_PEAK_LEFT_LAST_COL 15u
#define MOD_PEAK_RIGHT_COL 19
#define MOD_PEAK_WIDTH 5

/* The box around the AUTO TUNE soft key. */
#define AUTO_BOX_COL 29u
#define AUTO_BOX_WIDTH 10u

/* Frequency limits for manual tuning and automatic search. */
#define TUNE_MIN_HZ 1390000.0
#define TUNE_MAX_HZ 1200000000.0
#define RETUNE_HZ 5000.0
#define RETUNE_READINGS 3u
#define STEADY_HZ 1000.0 /* two readings of a transmitter are closer than this, noise is not */
#define STARTUP_TUNE_HZ 300000000.0
#define RECEIVER_THERE_READINGS 3u /* so many readings of the power in a row agree once the receiver is there */
#define RECEIVER_MOVE_MS 5000u     /* without power it counts as there after this time; measured: up to 2.4 s */
#define POWER_SAME_PART 16u        /* readings agree when they differ by no more than this part and a count */
#define POWER_PRESENT_COUNTS 10u   /* in the lowest range: above the rest of the meter, below what the RF counter needs */

/* Receiver tuning, from the local oscillator and IF plan. */
#define TUNE_OFFSET_HZ 110000.0
#define TUNE_STEP_HIGH_HZ 13800000.0
#define TUNE_STEP_LOW_HZ 3100000.0
#define TUNE_REFERENCE_HZ 10000000.0
#define TUNE_SCALE 0.00376
#define TUNE_LOW_LIMIT 5640.0
#define TUNE_SETUP_US 22u
#define TUNE_STROBE_US 106u
#define BAND_HIGH_FLAG 0x80u
#define RF_CONTROL_STROBE 0x01u
#define RF_CONTROL_RUN 0x10u
#define RF_CONTROL_LOW_BAND 0x02u
#define RF_CONTROL_POWER_RANGE 0x08u

/* Measurement. */
#define ONE_PORT_POWER_FACTOR 4.0 /* the shared socket path halves the power reading twice */
#define AF_ATTENUATOR_ORIGINAL 200 /* 0.1 dB: the one accessory the original firmware knows */
#define VOLTS_AT_0DBM_600_OHM 0.7746
#define AF_ACCESSORY_COL 9u
#define PATH_PEAK 0x00u
#define PATH_POWER 0x02u
#define PATH_NOTCH 0x01u
#define DIST_NOTCH_PASSES 3u
#define DIST_FACTOR 10.0
#define DIST_MAX_PERCENT 100.0
#define POWER_VOLTS_FACTOR 6.052
#define MW_PER_VOLT_SQUARED 20.0  /* power in mW into 50 ohms */
#define POWER_RANGE_BOTTOM 1u
#define POWER_RANGE_DEFAULT 6u
#define POWER_RANGE_NO_PAD 3u    /* the highest one without the 20 dB pad */
#define POWER_RANGE_TOP_N 7u
#define POWER_RANGE_TOP_BNC 8u
#define POWER_RANGE_LOW 4u       /* calibration tables have an extra set below this range */
#define POWER_RANGE_EXTRA 7u     /* this range has an additional correction */
#define MOD_RANGE_TOP 9u
#define MOD_RANGE_BOTTOM_AM 9u
#define MOD_RANGE_BOTTOM_ANGLE 6u
#define PEAK_FULL_SCALE 255u
#define PEAK_STEADY_PART 32u /* from one pass to the next, the peaks of a steady signal fall by less than this part */
#define PEAK_REST_COUNTS 4u  /* no more than this does not matter in the lowest range: 40 Hz of FM, 2 % of AM */
#define PEAK_FALL_MS 5000u   /* after this time the peak detectors have lost any signal before */
#define SCOPE_GAIN_FM_AM 9u
#define SCOPE_GAIN_PHASE 10u
#define POWER_CALIBRATED_LOSS 200 /* 0.1 dB: the power calculation assumes the 20 dB pad of the N socket */

/* EEPROM calibration tables for the power meter. */
#define CAL_POWER_HIGH 0xF7AAu
#define CAL_POWER_LOW 0xF69Cu
#define CAL_POWER_EXTRA 0xF6BFu
#define CAL_LOW_RANGE_OFFSET_HIGH 0x2Bu
#define CAL_LOW_RANGE_OFFSET_LOW 0x0Eu

#define AF_FREQ_MIN 200L
#define AF_FREQ_MAX 200000L
#define AF_FREQ_FINE_LIMIT 32768L
#define AF_LEVEL_MAX_MV 2550L
#define AF_FREQ_FIXED 10000L
#define AF_TRANSMIT_NIBBLE_OFF 4u
#define AF_LEVEL_DEFAULT_TENTH_MV 100L /* 10 mV after the attenuator: safe for any microphone input */

typedef enum { MOD_AM = 1, MOD_FM = 2, MOD_PM = 3 } mod_kind;
typedef enum { STEP_FIRST, STEP_PEAK_POS, STEP_PEAK_NEG, STEP_DIST, STEP_POWER, STEP_AUX } tx_step;
typedef enum { GROUP_NONE, GROUP_RF, GROUP_AF } tx_group;
typedef enum { FIELD_NONE, FIELD_FREQ, FIELD_LEVEL } tx_field;

static struct {
    tx_step step;
    uint8_t switching_done;
    uint8_t peak_pos, peak_neg, peak_range, pending_peak_range;
    uint8_t power_adc, power_range, pending_power_range;
    /* Both tests begin with the 20 dB pad in, for a strong transmitter. Behind it, a weak one leaves the FM demodulator
     * silent or noisy, and the RF counter gives a wrong number, sometimes the same one twice. So their readings do not
     * count until the pad is out, or the power does not call for a lower range. */
    uint8_t pad_undecided;
    uint8_t aux;
    double power_mw;
    double mod_level, mod_peak_pos, mod_peak_neg;
    meter_smoother mod_filter;
    uint8_t mod_outdated; /* mod_level, the peaks and the distortion are of the test or demodulator before */
    uint8_t outdated_before; /* they were so already before the last change */
    uint8_t last_peak;    /* the higher one of the last pass */
    uint32_t outdated_at; /* in ms */
    uint8_t new_readings;

    mod_kind mod;
    uint8_t sel;
    uint8_t filter;

    uint8_t manual, two_tone, audio, selftest;
    double tuned_hz;
    uint8_t band;
    uint8_t retune_left;
    char manual_text[ENTRY_SIZE + UNIT_SIZE];
    double measured_hz;
    uint8_t have_measurement;
    double counted_hz; /* the last reading of the RF counter, also one that does not count; 0 = none yet */
    uint8_t steady; /* the last two of them agree */
    uint8_t retuned; /* what the demodulator gave before does not count any more */
    /* The oscillator of the receiver is slow. After a change there is no IF, then the IF swings and the demodulator gives
     * bursts of noise, for up to 2 s together. The power is measured at the IF too: once it stands, so does the IF. */
    uint8_t receiver_moves;
    uint32_t moved_at; /* in ms */
    uint16_t tuning_word;
    uint8_t same_power, last_power_adc;
    uint8_t sideband;     /* SIDEBAND_*: with AM, the carrier is shown instead of the frequency counted */

    uint8_t scope_shown;
    uint8_t manual_recalled, recall_scope;
    uint8_t duplex_one_port;
    tx_group recall_group;
    tx_field recall_field;

    uint8_t dist_on, dist_passes;
    uint8_t dist_volts_adc, dist_volts_range, dist_pending_volts;
    uint8_t dist_notch_adc, dist_notch_range, dist_pending_notch;
    double dist_percent;

    int32_t af_freq;      /* 0.1 Hz */
    int32_t af_level;     /* 0.1 mV */
    int32_t af_freq_inc, af_level_inc;
    char af_freq_inc_text[ENTRY_SIZE + UNIT_SIZE];
    uint8_t entering_inc;
    uint8_t cursor_col, cursor_row, cursor_shown;

    tx_group group;
    tx_field field;
    char entry[ENTRY_SIZE];
    uint8_t entry_len;
} tx;

static bargraph power_bar, mod_bar, mod_neg_bar, dist_bar;

/* ---- helpers ------------------------------------------------------------------------- */

static void entry_clear(void)
{
    tx.entry_len = 0;
    tx.entry[0] = 0;
}

/* Linear interpolation in a calibration table of bytes, rounded. */
static uint8_t table_value(uint16_t table, double position)
{
    if (position < 0.0)
        position = 0.0;
    double whole = floor(position);
    double t = position - whole;
    uint16_t index = (uint16_t)whole;
    double first = hal_read((uint16_t)(table + index));
    double second = hal_read((uint16_t)(table + index + 1u));
    return (uint8_t)((1.0 - t) * first + t * second + 0.5);
}

static double high_band_correction(double mhz, uint8_t range)
{
    uint16_t table = CAL_POWER_HIGH;
    double start, step;

    if (mhz > 1020.0)
        mhz = 1020.0;
    if (mhz < 650.0) {
        start = 0.1;
        step = 50.0;
    } else if (mhz < 810.0) {
        start = 650.0;
        step = 20.0;
        table += 0x0Du;
    } else {
        start = 810.0;
        step = 10.0;
        table += 0x15u;
    }
    if (range < POWER_RANGE_LOW)
        table += CAL_LOW_RANGE_OFFSET_HIGH;
    return (table_value(table, (mhz - start) / step) + 100.0) / 200.0;
}

static double low_band_correction(double mhz, uint8_t band, uint8_t range)
{
    uint16_t table = CAL_POWER_LOW;
    double start, step;

    if (band == 1) {
        start = 1.3;
        step = 0.85;
    } else if (band == 2) {
        start = 2.9;
        step = 1.6;
        table += 3u;
    } else if (band == 3) {
        start = 6.0;
        step = 3.2;
        table += 6u;
    } else if (band >= 5) {
        start = 12.2;
        step = 45.3;
        table += 9u;
    } else {
        start = 9.1;
        step = 3.2;
        table += 8u;
    }
    if (range < POWER_RANGE_LOW)
        table += CAL_LOW_RANGE_OFFSET_LOW;
    return (table_value(table, (mhz - start) / step) + 250.0) / 400.0;
}

static double power_correction(uint8_t range)
{
    double mhz = tx.tuned_hz / 1000000.0;
    double factor = (tx.band & BAND_HIGH_FLAG) ? high_band_correction(mhz, range)
                                               : low_band_correction(mhz, tx.band, range);

    if (range == POWER_RANGE_EXTRA || tx.duplex_one_port) {
        double limited = mhz > 1020.0 ? 1020.0 : mhz;
        factor *= (table_value(CAL_POWER_EXTRA, (limited - 0.1) / 50.0) + 810.0) / 1000.0;
    }
    return factor;
}

/* ---- tuning -------------------------------------------------------------------------- */

/* With the times of the original. The chip needs 30 ns (MC145145), but what the lines into the RF box need is not
 * known. */
static void strobe_tuning_word(uint8_t word)
{
    hal_write(REG_RF_SELECT, word);
    hal_delay_us(TUNE_SETUP_US);
    rfcounter_set_control(RF_CONTROL_STROBE | RF_CONTROL_RUN, RF_CONTROL_STROBE | RF_CONTROL_RUN);
    hal_delay_us(TUNE_STROBE_US);
    rfcounter_set_control(RF_CONTROL_STROBE, 0);
    hal_delay_us(TUNE_STROBE_US);
}

static void tune_receiver(double hz)
{
    double offset = hz + TUNE_OFFSET_HZ;
    double n = floor(offset / TUNE_STEP_HIGH_HZ + 1.0);
    double value = (offset - n * TUNE_REFERENCE_HZ) * TUNE_SCALE / n;
    uint8_t band = (uint8_t)((uint8_t)n | BAND_HIGH_FLAG);

    if (value < TUNE_LOW_LIMIT) {
        rfcounter_set_control(RF_CONTROL_LOW_BAND, RF_CONTROL_LOW_BAND);
        n = floor(offset / TUNE_STEP_LOW_HZ + 1.0);
        band = (uint8_t)n;
        value = offset * TUNE_SCALE / n;
    } else {
        rfcounter_set_control(RF_CONTROL_LOW_BAND, 0);
    }

    uint16_t word = (uint16_t)(value + 0.5);
    tx.band = band;
    tx.tuned_hz = hz;
    for (uint8_t nibble = 0; nibble < 4; nibble++)
        strobe_tuning_word((uint8_t)(((word >> (nibble * 4u)) & 0x0Fu) | (nibble << 4)));
    if (word != tx.tuning_word && !tx.selftest) { /* that has its own times */
        tx.receiver_moves = tx.retuned = 1;
        tx.moved_at = hal_millis();
        tx.same_power = 0;
    }
    tx.tuning_word = word;
}

static uint8_t receiver_is_on(double hz)
{
    double error = hz - tx.tuned_hz;

    return (error < 0 ? -error : error) <= RETUNE_HZ;
}

/* The receiver follows a transmitter that has moved: once two readings in a row that are off agree, or after
 * RETUNE_READINGS that are off. */
static void follow_transmitter(double hz)
{
    if (hz > TUNE_MIN_HZ && !receiver_is_on(hz)) {
        if (--tx.retune_left == 0 || tx.steady) {
            tune_receiver(hz);
            tx.retune_left = RETUNE_READINGS;
            tx.retuned = tx.steady;
            tx.receiver_moves &= tx.steady; /* otherwise it may never stand still */
        }
    } else {
        tx.retune_left = RETUNE_READINGS;
    }
}

static void forget_carrier(void)
{
    tx.have_measurement = 0;
    tx.counted_hz = 0.0;
    tx.retune_left = RETUNE_READINGS;
    tx.retuned = 0;
}

/* A reading of the RF counter, in the transmitter test and in DUPLEX. Returns 0 if it may be wrong; one that agrees with
 * the frequency of the receiver is right at any time. */
static uint8_t take_counter_reading(double hz)
{
    tx.steady = tx.counted_hz > 0.0 && hz - tx.counted_hz < STEADY_HZ && tx.counted_hz - hz < STEADY_HZ;
    tx.counted_hz = hz;
    if (tx.pad_undecided && !receiver_is_on(hz))
        return 0;
    tx.measured_hz = hz;
    tx.have_measurement = 1;
    if (!tx.manual)
        follow_transmitter(hz);
    return 1;
}

/* ---- measurement --------------------------------------------------------------------- */

static void apply_power_range(uint8_t range)
{
    static const uint8_t power_range_switches[8] = {0x00, 0x8C, 0x4C, 0x0C, 0x84, 0x44, 0x04, 0x00};
    static uint8_t relays = 0xFFu;
    uint8_t switches = power_range_switches[range > 7 ? 7 : range];

    /* The pad relays (bits 3-2) also feed the RF counter: a count whose gate was open while they
     * moved is short. Bits 7-6 only set the meter's gain. */
    if ((switches & POWER_RANGE_RELAYS) != relays) {
        relays = switches & POWER_RANGE_RELAYS;
        rfcounter_start_after(RELAYS_SETTLE_US);
    }
    meter_set_filter_extra(0xC0u, switches);
    rfcounter_set_control(RF_CONTROL_POWER_RANGE, switches);
    level_set_power_range_bit((switches & 0x04u) != 0);
    meter_select_path(PATH_POWER);
}

static uint8_t power_range_top(void)
{
    return tx.sel == 1 ? POWER_RANGE_TOP_N : POWER_RANGE_TOP_BNC;
}

static uint8_t next_power_range(void)
{
    return meter_adjust_range(tx.power_adc, tx.power_range, POWER_RANGE_BOTTOM, power_range_top());
}

static uint8_t mod_range_bottom(void)
{
    return tx.mod == MOD_AM ? MOD_RANGE_BOTTOM_AM : MOD_RANGE_BOTTOM_ANGLE;
}

/* From the two peaks of one pass. The peak detectors take seconds to fall, so after a change they still have the signal
 * before, or the noise of the change. A reading counts once a second pass shows that the peaks do not fall any more: a
 * lower range raises those of the new signal only. Nor does a full scale count where there is a higher range, or
 * anything while the receiver moves. */
static void update_modulation(void)
{
    double factor = meter_volts_per_count(tx.peak_range);
    double scale = tx.mod == MOD_FM ? 0.2 : (tx.mod == MOD_PM ? 0.1 : 1.0);
    double average = (tx.peak_pos + tx.peak_neg) / 2.0;
    uint8_t peak = tx.peak_pos > tx.peak_neg ? tx.peak_pos : tx.peak_neg;
    uint8_t falling = (peak > PEAK_REST_COUNTS || tx.peak_range > mod_range_bottom())
                      && peak + peak / PEAK_STEADY_PART < tx.last_peak;
    uint8_t clipped = peak == PEAK_FULL_SCALE && tx.peak_range < MOD_RANGE_TOP;

    tx.last_peak = peak;
    if (tx.receiver_moves
        || (tx.mod_outdated && (falling || clipped || tx.pad_undecided)
            && (uint32_t)(hal_millis() - tx.outdated_at) < PEAK_FALL_MS))
        return;
    tx.mod_level = meter_smooth(&tx.mod_filter, average * factor * scale);
    tx.mod_peak_pos = tx.peak_pos * factor * scale;
    tx.mod_peak_neg = tx.peak_neg * factor * scale;
    tx.mod_outdated = 0;
}

static void update_power(void)
{
    double volts = tx.power_adc * POWER_VOLTS_FACTOR * meter_volts_per_count(tx.power_range);

    volts *= power_correction(tx.power_range);
    tx.power_mw = volts * volts * MW_PER_VOLT_SQUARED;
    if (tx.selftest)
        tx.power_mw *= ONE_PORT_POWER_FACTOR;
    else if (tx.duplex_one_port)
        tx.power_mw *= ONE_PORT_POWER_FACTOR * pow(10.0, level_external_attenuator(0) / 100.0);
    else
        tx.power_mw *= pow(10.0, (level_socket_loss(tx.sel == 0) - POWER_CALIBRATED_LOSS) / 100.0);
    tx.new_readings = 1;
}

/* After each reading of the power. Once the receiver has got there, the modulation starts anew. */
static void watch_receiver(void)
{
    uint8_t change = tx.power_adc > tx.last_power_adc ? tx.power_adc - tx.last_power_adc : tx.last_power_adc - tx.power_adc;

    tx.last_power_adc = tx.power_adc;
    if (!tx.receiver_moves)
        return;
    if (tx.power_adc < POWER_PRESENT_COUNTS || next_power_range() != tx.power_range)
        tx.same_power = 0;
    else if (change > tx.power_adc / POWER_SAME_PART + 1u)
        tx.same_power = 1;
    else
        tx.same_power++;
    if (tx.same_power >= RECEIVER_THERE_READINGS || (uint32_t)(hal_millis() - tx.moved_at) >= RECEIVER_MOVE_MS) {
        tx.receiver_moves = 0;
        tx.retuned = 1;
    }
}

static void select_power_range(void)
{
    tx.pending_power_range = next_power_range();
    apply_power_range(tx.pending_power_range);
}

static void select_notch(void)
{
    tx.dist_pending_notch = meter_adjust_range(tx.dist_notch_adc, tx.dist_notch_range, tx.dist_volts_range, MOD_RANGE_TOP);
    meter_select_path(PATH_NOTCH);
    meter_select_range(tx.dist_pending_notch);
}

static void update_distortion(void)
{
    double volts = tx.dist_volts_adc * meter_volts_per_count(tx.dist_volts_range);
    double notch = tx.dist_notch_adc * meter_volts_per_count(tx.dist_notch_range);
    double percent = volts > 0.0 ? notch / volts * DIST_FACTOR : DIST_MAX_PERCENT;

    tx.dist_percent = percent > DIST_MAX_PERCENT ? DIST_MAX_PERCENT : percent;
}

/* Begins the passes with the power. Until the circuits have settled, the peak detectors are off, or they would hold the
 * noise of the relays and of the demodulator for seconds. The modulation is measured in the highest range first. */
static void start_passes(void)
{
    meter_set_peak_hold(1);
    select_power_range();
    tx.peak_pos = PEAK_FULL_SCALE; /* so that STEP_POWER stays in it */
    tx.peak_range = MOD_RANGE_TOP;
    tx.mod_filter.primed = 0;
    tx.dist_volts_range = tx.dist_pending_volts = MOD_RANGE_TOP;
    tx.dist_notch_range = tx.dist_pending_notch = MOD_RANGE_TOP;
    tx.dist_passes = 0;
    tx.switching_done = 0;
    tx.step = STEP_FIRST;
}

/* The places of the modulation readings stay empty until update_modulation has the first new one. */
static void outdate_modulation(void)
{
    tx.outdated_before = tx.mod_outdated;
    tx.mod_outdated = 1;
    tx.outdated_at = hal_millis();
    tx.last_peak = PEAK_FULL_SCALE; /* the first pass has nothing to compare with */
}

static void measurement_step(void)
{
    if (!adc_done())
        return; /* nor may a step switch the path or the range while a conversion runs */
    switch (tx.step) {
    case STEP_FIRST:
        if (!meter_settled())
            break;
        (void)adc_read_and_start(ADC_RMS); /* of the test or the demodulator before */
        afcounter_restart();
        tx.step = STEP_POWER;
        break;
    case STEP_PEAK_POS:
        tx.peak_pos = adc_read_and_start(ADC_PEAK_NEG);
        tx.peak_range = tx.pending_peak_range;
        tx.switching_done = 0;
        tx.step = STEP_PEAK_NEG;
        break;
    case STEP_PEAK_NEG:
        if (!tx.switching_done) {
            meter_set_peak_hold(1);
            if (!tx.dist_on) {
                select_power_range();
            } else if (tx.dist_passes == 0) {
                tx.dist_pending_volts = meter_adjust_range(tx.dist_volts_adc, tx.dist_volts_range,
                                                           mod_range_bottom(), MOD_RANGE_TOP);
                meter_select_range(tx.dist_pending_volts);
            } else {
                select_notch();
            }
            tx.switching_done = 1;
            break;
        }
        if (!meter_settled())
            break;
        tx.peak_neg = adc_read_and_start(ADC_RMS);
        update_modulation();
        tx.switching_done = 0;
        tx.step = tx.dist_on ? STEP_DIST : STEP_POWER;
        break;
    case STEP_DIST:
        if (tx.dist_passes == 0) {
            /* First the signal itself, then the same path through the notch. */
            if (!tx.switching_done) {
                select_notch();
                tx.switching_done = 1;
                break;
            }
            if (!meter_settled())
                break;
            tx.dist_volts_adc = adc_read_and_start(ADC_RMS);
            tx.dist_volts_range = tx.dist_pending_volts;
            update_distortion();
            tx.dist_passes = DIST_NOTCH_PASSES;
            tx.switching_done = 0;
            break;
        }
        if (!tx.switching_done) {
            select_power_range();
            tx.switching_done = 1;
            break;
        }
        if (!meter_settled())
            break;
        tx.dist_notch_adc = adc_read_and_start(ADC_RMS);
        tx.dist_notch_range = tx.dist_pending_notch;
        update_distortion();
        tx.dist_passes--;
        tx.switching_done = 0;
        tx.step = STEP_POWER;
        break;
    case STEP_POWER:
        meter_select_path(PATH_PEAK);
        meter_set_peak_hold(tx.receiver_moves);
        tx.pending_peak_range = meter_adjust_range(tx.peak_pos, tx.peak_range, mod_range_bottom(), MOD_RANGE_TOP);
        meter_select_range(tx.pending_peak_range);
        tx.power_adc = adc_read_and_start(ADC_AUX);
        tx.power_range = tx.pending_power_range;
        if (tx.power_range <= POWER_RANGE_NO_PAD || next_power_range() >= tx.power_range)
            tx.pad_undecided = 0;
        watch_receiver();
        update_power();
        tx.step = STEP_AUX;
        break;
    case STEP_AUX:
        if (!meter_settled())
            break;
        tx.aux = adc_read_and_start(ADC_PEAK_POS);
        tx.step = STEP_PEAK_POS;
        break;
    }
}

static uint8_t poll_mod_freq(void)
{
    if (afcounter_outdated() && (tx.pad_undecided || tx.receiver_moves)) {
        afcounter_restart();
        return 0;
    }
    return afcounter_poll();
}

/* ---- display ------------------------------------------------------------------------- */

static void format_rf(char *out, double hz)
{
    uint32_t value = (uint32_t)(hz + 0.5);

    if (value >= 1000000UL)
        put_text(put_fixed(out, value, 6), "MHz");
    else if (value >= 1000UL)
        put_text(put_fixed(out, value, 3), "kHz");
    else
        put_text(put_fixed(out, value, 0), "Hz");
}

/* A counter reading in tens of hertz, one decimal fewer in MHz. DUPLEX always uses this:
 * only 10 Hz resolution fits beside the receiver column. */
static void format_rf_tens(char *out, double hz)
{
    uint32_t tens = (uint32_t)(hz / 10.0 + 0.5);

    if (tens >= 100000UL)
        put_text(put_fixed(out, tens, 5), "MHz");
    else
        format_rf(out, hz);
}

static const char *format_power(char *out, double mw)
{
    if (mw < 0.3 && tx.sel == 0) {
        put_text(put_fixed(out, round_scaled(mw, 1000.0), 0), "uW");
        return "uW ";
    }
    if (mw < 3.0) {
        put_text(put_fixed(out, round_scaled(mw, 100.0), 2), "mW");
        return "mW ";
    }
    if (mw < 30.0) {
        put_text(put_fixed(out, round_scaled(mw, 10.0), 1), "mW");
        return "mW ";
    }
    if (mw < 300.0) {
        put_text(put_fixed(out, round_scaled(mw, 1.0), 0), "mW");
        return "mW ";
    }
    if (mw < 3000.0) {
        put_text(put_fixed(out, round_scaled(mw / 1000.0, 100.0), 2), "W");
        return "W  ";
    }
    if (mw < 30000.0) {
        put_text(put_fixed(out, round_scaled(mw / 1000.0, 10.0), 1), "W");
        return "W  ";
    }
    put_text(put_fixed(out, round_scaled(mw / 1000.0, 1.0), 0), "W");
    return "W  ";
}

static const char *mod_unit(void)
{
    return tx.mod == MOD_FM ? "kHz" : (tx.mod == MOD_AM ? "%" : "RAD");
}

static char *format_mod_value(char *out, double value)
{
    if (tx.mod == MOD_AM)
        return put_fixed(out, round_scaled(value, 1.0), 0);
    if (round_scaled(value, 100.0) == 0)
        return put_fixed(out, 0, 0);
    if (value < 10.0)
        return put_fixed(out, round_scaled(value, 100.0), 2);
    return put_fixed(out, round_scaled(value, 10.0), 1);
}

static void format_mod_level(char *out)
{
    put_text(format_mod_value(out, tx.mod_level), mod_unit());
}

/* The peak readings beside the bars: the positive one ends at the bar, the negative starts there. */
static void draw_peak_values_at(uint8_t left_first, uint8_t left_last, uint8_t right)
{
    char text[12] = "";
    uint8_t length = 0;

    if (!tx.mod_outdated)
        format_mod_value(text, tx.mod_peak_pos);
    while (text[length])
        length++;
    for (uint8_t col = left_first; col <= left_last; col++) {
        uint8_t from_end = (uint8_t)(left_last - col);
        screen_put(col, BAR_ZERO_ROW, from_end < length ? (uint8_t)text[length - 1u - from_end] : ' ');
    }
    if (!tx.mod_outdated)
        format_mod_value(text, tx.mod_peak_neg);
    print_field(right, BAR_ZERO_ROW, text, MOD_PEAK_WIDTH);
}

static void draw_peak_values(void)
{
    draw_peak_values_at(MOD_PEAK_LEFT_COL, MOD_PEAK_LEFT_LAST_COL, MOD_PEAK_RIGHT_COL);
}

/* An AF level in 0.1 mV: below 1 mV in uV, then mV, from 1 V in V. Nothing at all stays 0.0mV. */
static void format_af_level(char *out, double tenths_mv)
{
    uint32_t tenths_uv = round_scaled(tenths_mv, 1000.0);
    uint32_t level = round_scaled(tenths_mv, 1.0);

    if (tenths_uv && tenths_uv < 10000u)
        put_text(put_fixed(out, tenths_uv, 1), "uV");
    else if (level < 10000u)
        put_text(put_fixed(out, level, 1), "mV");
    else
        put_text(put_fixed(out, (level + 5u) / 10u, 3), "V");
}

/* The generator's DAC: 10, 2.5 or 1 mV per count in ranges 0, 1 and 2, levels in 0.1 mV. */
static const int32_t af_tenths_per_count[3] = {100L, 25L, 10L};
static const uint8_t af_range_bits[3] = {0x10u, 0x20u, 0x30u}; /* for synth_set_af_range */

static uint8_t af_dac_range(int32_t tenths_mv)
{
    return tenths_mv > 6375L ? 0u : (tenths_mv > 2550L ? 1u : 2u);
}

static uint8_t af_dac_count(int32_t tenths_mv, uint8_t range)
{
    int32_t step = af_tenths_per_count[range];

    return (uint8_t)((2L * tenths_mv + step) / (2L * step)); /* halves round up */
}

/* What the generator really makes of a level, in 0.1 mV. */
static int32_t af_output_level(int32_t tenths_mv)
{
    uint8_t range = af_dac_range(tenths_mv);

    return af_dac_count(tenths_mv, range) * af_tenths_per_count[range];
}

int16_t tx_af_attenuator(void)
{
    int16_t value;

    if (!param_get(PARAM_AF_ATTENUATOR))
        return 0;
    value = (int16_t)param_get_word(PARAM_AF_ATTEN_VALUE);
    if (!value)
        return AF_ATTENUATOR_ORIGINAL; /* the original firmware sets only the flag */
    return value > 0 && value <= TX_AF_ATTENUATOR_MAX ? value : 0; /* other instruments may hold anything here */
}

void tx_store_af_attenuator(int16_t tenths_db)
{
    param_set_word(PARAM_AF_ATTEN_VALUE, (uint16_t)tenths_db);
    param_set(PARAM_AF_ATTENUATOR, tenths_db ? 1u : 0u);
}

static double af_attenuator_factor(void)
{
    return pow(10.0, tx_af_attenuator() / 200.0);
}

/*
 * The generator's own level in 0.1 mV for a level wanted after the attenuator. Negative stays
 * negative and anything above the generator's range comes back just above it.
 */
static int32_t af_level_before_attenuator(double wanted)
{
    double level = wanted * af_attenuator_factor();

    if (level < 0.0)
        return -1;
    if (level >= AF_LEVEL_MAX_MV * 10.0 + 0.5)
        return AF_LEVEL_MAX_MV * 10L + 1;
    return (int32_t)floor(level + 0.5);
}

/* The generator level to start from: 10 mV as it leaves the attenuator accessory. */
static int32_t af_level_default(void)
{
    return af_level_before_attenuator(AF_LEVEL_DEFAULT_TENTH_MV);
}

/* A recalled generator level, or the start level if the stored one is damaged. */
static int32_t af_level_recalled(int32_t tenths_mv)
{
    return tenths_mv >= 0 && tenths_mv <= AF_LEVEL_MAX_MV * 10L ? tenths_mv : af_level_default();
}

/* An AF level typed with the V, mV or uV key, in 0.1 mV. */
static uint8_t af_level_entry(const char *entry, uint8_t entry_len, uint8_t unit_key, double *tenths_mv)
{
    double per_unit = unit_key == KEY_MHZ ? 10000.0 : (unit_key == KEY_KHZ ? 10.0 : (unit_key == KEY_HZ ? 0.01 : 0.0));
    double value;

    if (per_unit == 0.0 || !parse_entry_number(entry, entry_len, &value))
        return 0;
    *tenths_mv = value * per_unit;
    return 1;
}

/* The level as it really leaves the generator and the optional accessories. */
static void format_shown_af_level(char *out, int32_t tenths_mv)
{
    double shown = af_output_level(tenths_mv) / af_attenuator_factor();

    if (param_get(PARAM_AF_600_OHM) && shown > 0.0) {
        double dbm = 20.0 * log10(shown / 10000.0 / VOLTS_AT_0DBM_600_OHM);
        uint32_t tenths = round_scaled(dbm < 0.0 ? -dbm : dbm, 10.0);

        if (dbm < 0.0 && tenths)
            *out++ = '-';
        put_text(put_fixed(out, tenths, 1), "dBm");
    } else {
        format_af_level(out, shown);
    }
}

static void draw_box(uint8_t show)
{
    for (uint8_t col = AUTO_BOX_COL; col < AUTO_BOX_COL + AUTO_BOX_WIDTH; col++) {
        uint8_t edge = col == AUTO_BOX_COL || col == AUTO_BOX_COL + AUTO_BOX_WIDTH - 1u;
        uint8_t first = col == AUTO_BOX_COL;
        uint8_t top = first ? SCREEN_BOX_TOP_LEFT : SCREEN_BOX_TOP_RIGHT;
        uint8_t bottom = first ? SCREEN_BOX_BOTTOM_LEFT : SCREEN_BOX_BOTTOM_RIGHT;

        screen_put(col, 0, show ? (edge ? top : SCREEN_BOX_HORIZONTAL) : ' ');
        screen_put(col, 2, show ? (edge ? bottom : SCREEN_BOX_HORIZONTAL) : ' ');
    }
    if (show) {
        screen_put(AUTO_BOX_COL, 1, SCREEN_BOX_SIDE);
        screen_print(AUTO_BOX_COL + 1, 1, "AUTO TUNE");
        screen_put(AUTO_BOX_COL + AUTO_BOX_WIDTH, 1, SCREEN_BOX_TIP);
    } else {
        for (uint8_t col = AUTO_BOX_COL; col <= AUTO_BOX_COL + AUTO_BOX_WIDTH; col++)
            screen_put(col, 1, ' ');
    }
}

/* Three significant digits, as the field is narrow. */
static void format_offset(char *out, double hz)
{
    if (hz < 999.5)
        put_text(put_fixed(out, (uint32_t)(hz + 0.5), 0), "Hz");
    else if (hz < 9995.0)
        put_text(put_fixed(out, round_scaled(hz, 0.1), 2), "kHz");
    else if (hz < 99950.0)
        put_text(put_fixed(out, round_scaled(hz, 0.01), 1), "kHz");
    else if (hz < 999500.0)
        put_text(put_fixed(out, round_scaled(hz, 0.001), 0), "kHz");
    else if (hz < 9995000.0)
        put_text(put_fixed(out, round_scaled(hz, 0.0001), 2), "MHz");
    else if (hz < 99950000.0)
        put_text(put_fixed(out, round_scaled(hz, 0.00001), 1), "MHz");
    else
        put_text(put_fixed(out, round_scaled(hz, 0.000001), 0), "MHz");
}

/*
 * Not in the original: in an SSB test the transmitter is modulated with the AF generator's tone,
 * and what the counter sees is the carrier plus (USB) or minus (LSB) that tone. The frequency
 * shown, and the offset from a typed frequency, are those of the carrier.
 */
static uint8_t shown_sideband(void)
{
    return tx.mod == MOD_AM ? tx.sideband : SIDEBAND_NONE;
}

static double carrier_hz(void)
{
    double tone_hz = tx.af_freq / 10.0;

    if (tx.measured_hz < TUNE_MIN_HZ)
        return tx.measured_hz; /* no transmitter there */
    if (shown_sideband() == SIDEBAND_USB)
        return tx.measured_hz - tone_hz;
    if (shown_sideband() == SIDEBAND_LSB)
        return tx.measured_hz + tone_hz;
    return tx.measured_hz;
}

static void draw_offset(void)
{
    char text[16];
    char *out = text;

    if (!tx.manual) {
        print_field(OFFSET_LABEL_COL, OFFSET_ROW, "", 15);
        return;
    }
    screen_print(OFFSET_LABEL_COL, OFFSET_ROW, "OFFSET:");
    if (!tx.have_measurement) {
        print_field(OFFSET_VALUE_COL, OFFSET_ROW, "", OFFSET_VALUE_WIDTH);
        return;
    }
    double offset = carrier_hz() - tx.tuned_hz;
    double magnitude = offset < 0.0 ? -offset : offset;

    *out++ = offset < 0.0 ? '-' : '+';
    format_offset(out, magnitude);
    print_field(OFFSET_VALUE_COL, OFFSET_ROW, text, OFFSET_VALUE_WIDTH);
    readings_set(READING_RF_COUNTER, text);
}

/* The next digits go to the transmitter's frequency. */
static uint8_t rf_selected(void)
{
    return tx.group != GROUP_AF && tx.field == FIELD_FREQ;
}

static uint8_t rf_entry_active(void)
{
    return rf_selected() && tx.entry_len;
}

static void draw_rf_label(void)
{
    for (uint8_t col = 1; col <= 7; col++)
        screen_put(col, 1, ' ');
    if (rf_selected()) {
        screen_print_reverse(1, 2, "TX");
        screen_print_reverse(4, 2, "FREQ");
    } else {
        screen_print(1, 2, "TX FREQ");
    }
}

static void draw_frequency(void)
{
    char text[20];
    double band_hz = tx.manual ? tx.tuned_hz : (tx.have_measurement ? carrier_hz() : 0.0);
    const char *band = band_hz > 0.0 && !rf_entry_active() ? ham_band_name((uint32_t)(band_hz / 10.0 + 0.5)) : 0;

    print_field(BAND_COL, BAND_ROW, band ? band : "", BAND_WIDTH);
    if (rf_entry_active()) {
        print_field(VALUE_COL, 2, tx.entry, VALUE_WIDTH);
    } else if (tx.manual) {
        print_field(VALUE_COL, 2, tx.manual_text, VALUE_WIDTH);
    } else if (tx.have_measurement) {
        if (rfcounter_resolution_hz() == 1)
            format_rf(text, carrier_hz());
        else
            format_rf_tens(text, carrier_hz());
        print_field(VALUE_COL, 2, text, VALUE_WIDTH);
        readings_set(READING_RF_COUNTER, text);
    } else {
        print_field(VALUE_COL, 2, "", VALUE_WIDTH);
    }
}

static void draw_filter(void)
{
    readings_set(READING_FILTER,
                 print_filter_name(FILTER_VALUE_COL, FILTER_ROW, FILTER_VALUE_WIDTH, tx.filter, "15kHz LP"));
}

/* A selected value is shown in reverse field, without its unit. */
static void print_value(uint8_t row, const char *text, uint8_t width, uint8_t selected)
{
    uint8_t digits = 0;

    for (uint8_t col = VALUE_COL; col < VALUE_COL + width; col++)
        screen_put(col, (uint8_t)(row - 1u), ' ');
    if (!selected) {
        print_field(VALUE_COL, row, text, width);
        return;
    }
    while ((text[digits] >= '0' && text[digits] <= '9') || text[digits] == '.' || text[digits] == '-')
        digits++;
    print_field(VALUE_COL, row, "", width);
    for (uint8_t i = 0; i < digits; i++) {
        char single[2] = {text[i], 0};
        screen_print_reverse((uint8_t)(VALUE_COL + i), row, single);
    }
    screen_print((uint8_t)(VALUE_COL + digits), row, text + digits);
}

static void draw_af(void)
{
    char text[20];
    uint8_t af = tx.group == GROUP_AF;
    uint8_t typing_value = af && !tx.entering_inc && tx.entry_len;

    for (uint8_t col = AF_LABEL_COL; col < VALUE_COL; col++)
        screen_put(col, AF_FREQ_ROW - 1u, ' ');
    if (af) {
        screen_print_reverse(AF_LABEL_COL, AF_FREQ_ROW, "AF");
        screen_print_reverse(AF_LABEL_COL + 3, AF_FREQ_ROW, "GEN");
    } else {
        screen_print(AF_LABEL_COL, AF_FREQ_ROW, "AF GEN");
    }

    for (uint8_t col = TWO_TONE_COL; col < TWO_TONE_COL + 2u; col++) {
        screen_put(col, TWO_TONE_ROW - 1u, ' ');
        screen_put(col, TWO_TONE_ROW, ' ');
    }
    if (tx.two_tone)
        screen_print_reverse(TWO_TONE_COL, TWO_TONE_ROW, "2T");

    if (typing_value && tx.field == FIELD_FREQ) {
        print_value(AF_FREQ_ROW, tx.entry, AF_FREQ_WIDTH, 0);
    } else {
        put_audio_freq(text, (uint32_t)tx.af_freq);
        print_value(AF_FREQ_ROW, text, AF_FREQ_WIDTH, af && tx.field == FIELD_FREQ && !tx.entering_inc);
        readings_set(READING_AF_GEN_FREQ, text);
    }
    if (typing_value && tx.field == FIELD_LEVEL) {
        print_value(AF_LEVEL_ROW, tx.entry, AF_LEVEL_WIDTH, 0);
    } else {
        format_shown_af_level(text, tx.af_level);
        print_value(AF_LEVEL_ROW, text, AF_LEVEL_WIDTH, af && tx.field == FIELD_LEVEL && !tx.entering_inc);
        if (tx_af_attenuator())
            screen_print_reverse(AF_ACCESSORY_COL, AF_LEVEL_ROW, "A");
        readings_set(READING_AF_GEN_LEVEL, text);
    }

    for (uint8_t col = AF_INC_COL; col < AF_INC_COL + 3u; col++)
        screen_put(col, AF_FREQ_ROW - 1u, ' ');
    if (tx.entering_inc)
        screen_print_reverse(AF_INC_COL, AF_FREQ_ROW, "INC");
    else
        screen_print(AF_INC_COL, AF_FREQ_ROW, "INC");
    screen_print(AF_INC_COL + 3, AF_FREQ_ROW, ":");

    if (tx.entering_inc && tx.field == FIELD_FREQ)
        print_field(AF_INC_FREQ_COL, AF_FREQ_ROW, tx.entry, AF_INC_FREQ_WIDTH);
    else
        print_field(AF_INC_FREQ_COL, AF_FREQ_ROW, tx.af_freq_inc_text, AF_INC_FREQ_WIDTH);
    if (tx.entering_inc && tx.field == FIELD_LEVEL) {
        print_field(AF_INC_LEVEL_COL, AF_FREQ_ROW, tx.entry, AF_INC_LEVEL_WIDTH);
    } else if (tx.af_level_inc) {
        format_af_level(text, tx.af_level_inc / af_attenuator_factor());
        print_field(AF_INC_LEVEL_COL, AF_FREQ_ROW, text, AF_INC_LEVEL_WIDTH);
    } else {
        print_field(AF_INC_LEVEL_COL, AF_FREQ_ROW, "", AF_INC_LEVEL_WIDTH);
    }
}

/* Shows where the next digit of a keypad entry goes. */
static void draw_cursor(void)
{
    if (tx.cursor_shown)
        screen_put(tx.cursor_col, tx.cursor_row, ' ');
    tx.cursor_shown = 0;
    if (!tx.entry_len && !rf_selected())
        return;
    if (tx.entering_inc) {
        tx.cursor_col = tx.field == FIELD_FREQ ? AF_INC_FREQ_COL : AF_INC_LEVEL_COL;
        tx.cursor_row = AF_FREQ_ROW + 1;
    } else {
        tx.cursor_col = VALUE_COL;
        tx.cursor_row = tx.group != GROUP_AF ? 3 : (tx.field == FIELD_FREQ ? AF_FREQ_ROW + 1 : AF_LEVEL_ROW + 1);
    }
    tx.cursor_col = (uint8_t)(tx.cursor_col + tx.entry_len);
    screen_put(tx.cursor_col, tx.cursor_row, SCREEN_CURSOR);
    tx.cursor_shown = 1;
}

/* The bars of the positive and negative peaks, at the columns of the transmitter test or of DUPLEX. */
static void init_mod_bars(uint8_t title_col, uint8_t bar_col, uint8_t scale_col, uint8_t unit_col, uint8_t neg_bar_col)
{
    static const uint8_t ranges[4][2] = {{0, 0}, {BAR_SCALE_10, BAR_SCALE_100}, {2, BAR_SCALE_30}, {2, BAR_SCALE_10}};

    screen_print(title_col, BAR_TITLE_ROW, tx.mod == MOD_FM ? "FM" : (tx.mod == MOD_AM ? "AM" : MOD_TITLE_PHASE));
    bargraph_init(&mod_bar, bar_col, (uint8_t)(bar_col + 1u), scale_col, unit_col, ranges[tx.mod][0],
                  ranges[tx.mod][1], 0);
    bargraph_init_mirrored(&mod_neg_bar, neg_bar_col);
}

static void draw_mod_bars(void)
{
    init_mod_bars(MOD_TITLE_COL, MOD_BAR_COL, MOD_SCALE_COL, MOD_UNIT_COL, MOD_NEG_BAR_COL);
}

/* The unit beside the modulation bar, in its three places. */
static const char *mod_bar_unit(void)
{
    return tx.mod == MOD_FM ? "kHz" : (tx.mod == MOD_AM ? "%  " : "RAD");
}

static void draw_power_bar(void)
{
    uint8_t low = tx.sel == 0 && !level_external_attenuator(1);

    screen_print(POWER_TITLE_COL, BAR_TITLE_ROW, "POWER");
    bargraph_init(&power_bar, POWER_BAR_COL, POWER_BAR_COL + 1, POWER_SCALE_COL, POWER_UNIT_COL,
                  low ? 1u : BAR_SCALE_30, low ? 8u : 13u, 0);
}

static void draw_dist_label(void)
{
    if (tx.dist_on)
        screen_print(DIST_LABEL_COL, DIST_LABEL_ROW, "DISTN:");
    else
        print_field(DIST_LABEL_COL, DIST_LABEL_ROW, "", VALUE_WIDTH);
}

static void clear_dist_bar(void)
{
    for (uint8_t row = BAR_TITLE_ROW; row <= 31; row++)
        for (uint8_t col = DIST_AREA_FIRST_COL; col <= DIST_AREA_LAST_COL; col++)
            screen_put(col, row, ' ');
}

static void draw_dist_bar(void)
{
    screen_print(DIST_TITLE_COL, BAR_TITLE_ROW, "DISTN");
    bargraph_init(&dist_bar, DIST_BAR_COL, DIST_BAR_COL + 1, DIST_SCALE_COL, DIST_UNIT_COL,
                  BAR_SCALE_10, BAR_SCALE_30, 0);
}

static void draw_bars_area(void)
{
    screen_put(BAR_PLUS_COL, BAR_SIGN_ROW, '+');
    screen_put(BAR_MINUS_COL, BAR_SIGN_ROW, '-');
    draw_peak_values();
    draw_power_bar();
    draw_mod_bars();
    if (tx.dist_on)
        draw_dist_bar();
}

static void draw_static(void)
{
    screen_clear();
    screen_print(10, 0, "TRANSMITTER TEST");
    for (uint8_t col = 10; col < 26; col++)
        screen_put(col, 1, SCREEN_UNDERLINE);
    screen_print(8, 2, " :");
    screen_print(4, 4, "POWER:");
    screen_print(0, 6, "MOD FREQ :");
    screen_print(4, 8, "LEVEL:");
    screen_print(FILTER_LABEL_COL, FILTER_ROW, "FILTER:");
    screen_print(AF_LABEL_COL + 6, AF_FREQ_ROW, ":");
    draw_dist_label();
    draw_bars_area();
}

static void draw_external_attenuator(void)
{
    app_draw_external_attenuator(EXT_MARK_COL, EXT_MARK_ROW, tx.sel == 0);
}

static void draw_all(void)
{
    draw_box(tx.manual);
    draw_rf_label();
    draw_external_attenuator();
    draw_frequency();
    draw_offset();
    draw_filter();
    draw_af();
    draw_cursor();
}

/* The modulation reading; in the SSB test USB or LSB follows it on the screen, not over GPIB, in
 * the same column whatever the number of digits, and at least one space after a longer reading.
 * After a change of test or demodulator the place stays empty until the first reading of its own. */
static void draw_mod_level(void)
{
    char text[20] = "";
    char *end;

    if (!tx.mod_outdated) {
        format_mod_level(text);
        readings_set(READING_MOD_LEVEL, text);
    }
    end = text + strlen(text);
    if (shown_sideband() != SIDEBAND_NONE) {
        do
            *end++ = ' ';
        while (end < text + SIDEBAND_OFFSET);
        put_text(end, shown_sideband() == SIDEBAND_USB ? "USB" : "LSB");
    }
    print_field(VALUE_COL, 8, text, VALUE_WIDTH);
}

/* The readings of the modulation in numbers. */
static void draw_modulation(void)
{
    char text[20];

    draw_mod_level();
    if (!tx.mod_outdated) {
        put_text(format_mod_value(text, tx.mod_peak_pos), mod_unit());
        readings_set(READING_PEAK_POS, text);
        put_text(format_mod_value(text, tx.mod_peak_neg), mod_unit());
        readings_set(READING_PEAK_NEG, text);
    }
    if (tx.dist_on) {
        *text = 0;
        if (!tx.mod_outdated) {
            put_text(put_fixed(text, round_scaled(tx.dist_percent, 10.0), 1), "%");
            readings_set(READING_TX_DISTORTION, text);
        }
        print_field(VALUE_COL, DIST_LABEL_ROW, text, DIST_VALUE_WIDTH);
    }
    if (!tx.scope_shown)
        draw_peak_values();
}

/* Not even over GPIB is the last reading given in the unit of a new demodulator. */
static void clear_modulation_readings(void)
{
    static const uint8_t outdated[] = {READING_MOD_LEVEL, READING_PEAK_POS, READING_PEAK_NEG, READING_TX_DISTORTION};

    for (uint8_t i = 0; i < sizeof outdated; i++)
        readings_set(outdated[i], "");
}

static void draw_readings(void)
{
    char text[20];
    const char *unit = format_power(text, tx.power_mw);

    print_field(VALUE_COL, 4, text, VALUE_WIDTH);
    readings_set(READING_POWER, text);
    draw_modulation();
    if (tx.scope_shown)
        return;

    bargraph_update(&power_bar, tx.power_mw, unit);
    if (tx.mod_outdated)
        return;
    bargraph_update(&mod_bar, tx.mod_peak_pos, mod_bar_unit());
    bargraph_update_mirrored(&mod_neg_bar, &mod_bar, tx.mod_peak_neg);
    if (tx.dist_on)
        bargraph_update(&dist_bar, tx.dist_percent, "%  ");
}

/* Nothing until the counter has a reading of the demodulated signal. */
static void format_mod_freq(char *out)
{
    *out = 0;
    if (!afcounter_outdated())
        put_measured_freq(out, afcounter_hz());
}

static void draw_af_counter(void)
{
    char text[20];

    format_mod_freq(text);
    print_field(VALUE_COL, 6, text, VALUE_WIDTH);
    readings_set(READING_MOD_FREQ, text);
    readings_set(READING_AF_FREQ, text);
}

/* What the demodulator gives is of another signal from now on. */
static void new_modulation(uint8_t update_display)
{
    outdate_modulation();
    start_passes();
    afcounter_new_signal();
    if (update_display) {
        clear_modulation_readings();
        draw_modulation();
        draw_af_counter();
    }
}

void tx_get_settings(instrument_settings *s)
{
    s->deviation = 15000u; /* the transmitter test has no modulation setting of its own */
    s->rf_hz = tx.manual ? (uint32_t)(tx.tuned_hz + 0.5) : 0u;
    s->manual = tx.manual;
    s->two_tone = tx.two_tone;
    s->af_freq = tx.af_freq;
    s->af_level = tx.af_level;
    s->mod_kind = (uint8_t)tx.mod;
    s->sideband = shown_sideband();
    s->input_select = tx.sel;
    s->filter = tx.filter;
    s->distortion = tx.dist_on;
    s->scope_shown = tx.scope_shown;
    s->af_freq_inc = tx.af_freq_inc;
    s->af_level_inc = tx.af_level_inc;
    s->group = tx.group == GROUP_AF ? 3u : 0u;
    s->field = tx.field == FIELD_FREQ ? 4u : (tx.field == FIELD_LEVEL ? 2u : 0u);
}

/* Takes effect at the next tx_enter. */
void tx_set_settings(const instrument_settings *s)
{
    uint8_t tunable = s->rf_hz >= TUNE_MIN_HZ && s->rf_hz <= TUNE_MAX_HZ;

    tx.manual = s->manual && tunable;
    tx.two_tone = s->two_tone;
    tx.tuned_hz = tunable ? (double)s->rf_hz : 0.0;
    tx.manual_recalled = tx.manual;
    tx.af_freq = s->af_freq;
    tx.af_level = af_level_recalled(s->af_level);
    tx.mod = s->mod_kind >= MOD_AM && s->mod_kind <= MOD_PM ? (mod_kind)s->mod_kind : MOD_FM;
    tx.sideband = tx.mod == MOD_AM && s->sideband <= SIDEBAND_LSB ? s->sideband : SIDEBAND_NONE;
    tx.sel = s->input_select & 1u;
    if (!s->audio) { /* otherwise they are those of AUDIO TEST */
        tx.filter = s->filter <= AF_FILTER_LOW_PASS_300 ? s->filter : AF_FILTER_BAND_PASS;
        tx.dist_on = s->distortion;
    }
    tx.recall_scope = s->scope_shown;
    tx.af_freq_inc = s->af_freq_inc >= 0 && s->af_freq_inc <= AF_FREQ_MAX ? s->af_freq_inc : 0;
    tx.af_level_inc = s->af_level_inc >= 0 && s->af_level_inc <= AF_LEVEL_MAX_MV * 10L ? s->af_level_inc : 0;
    tx.af_freq_inc_text[0] = 0;
    if (tx.af_freq_inc) {
        char *out = tx.af_freq_inc_text;
        uint32_t inc = (uint32_t)tx.af_freq_inc;

        if (inc < 10000u)
            put_text(put_fixed(out, inc / 10u, 0), "Hz");
        else
            put_text(put_fixed(out, inc / 10u, 3), "kHz");
    }
    tx.recall_group = s->group == 3u ? GROUP_AF : GROUP_NONE;
    tx.recall_field = s->field == 4u ? FIELD_FREQ : (s->field == 2u ? FIELD_LEVEL : FIELD_NONE);
}

void tx_publish_settings(void)
{
    char text[20];

    put_audio_freq(text, (uint32_t)tx.af_freq);
    readings_set(READING_AF_GEN_FREQ, text);
    format_shown_af_level(text, tx.af_level);
    readings_set(READING_AF_GEN_LEVEL, text);
}

void tx_refresh(void)
{
    draw_all();
}

uint8_t tx_manual(void) { return tx.manual; }
uint8_t tx_filter(void) { return tx.filter; }
uint8_t tx_distortion_on(void) { return tx.dist_on; }
uint8_t tx_input_select(void) { return tx.sel; }
void tx_set_input_select(uint8_t n_socket) { tx.sel = n_socket; }
uint8_t tx_mod_kind(void) { return (uint8_t)tx.mod; }

/* ---- public interface ---------------------------------------------------------------- */

/* The tuner chip needs these three words before the first frequency. */
static const uint8_t tuner_setup[] = {0x4E, 0x52, 0x69};

void tx_init(void)
{
    tx.mod = MOD_FM;
    tx.sideband = SIDEBAND_NONE;
    tx.sel = 1;
    tx.filter = AF_FILTER_BAND_PASS;
    tx.manual = 0;
    tx.retune_left = RETUNE_READINGS;
    tx.af_freq = 10000;
    tx.af_level = af_level_default();
    tx.af_freq_inc = 0;
    tx.af_level_inc = 0;
    tx.af_freq_inc_text[0] = 0;
    tx.dist_on = 0;
    tx.scope_shown = 0;
    tx.manual_recalled = 0;
    tx.recall_scope = 0;
    tx.recall_group = GROUP_NONE;
    tx.recall_field = FIELD_NONE;
    for (uint8_t i = 0; i < sizeof tuner_setup; i++)
        strobe_tuning_word(tuner_setup[i]);
    tune_receiver(STARTUP_TUNE_HZ);

    /* AF GEN OUTPUT carries the fixed 1 kHz source in the receiver test too. */
    uint8_t range = af_dac_range(tx.af_level);
    synth_set_af_range(af_range_bits[range]);
    hal_write(REG_AF_RANGE_DAC, af_dac_count(tx.af_level, range));
}

static void apply_scope_gain(void);
static scope_kind current_scope_kind(void);

static void apply_af_freq(void);

static void apply_af_level(void)
{
    static const uint8_t range_nibbles[3] = {4u, 2u, 6u};
    uint8_t range = af_dac_range(tx.af_level);
    uint8_t dac = af_dac_count(tx.af_level, range);

    /* The level goes to the fixed 1 kHz source or to the variable oscillator, or both. */
    if (tx.two_tone) {
        hal_write(REG_AF_LEVEL, dac);
        hal_write(REG_AF_RANGE_DAC, dac);
        modulation_set_transmit_nibble(range_nibbles[range]);
        synth_set_af_range(af_range_bits[range]);
    } else if (tx.af_freq == AF_FREQ_FIXED) {
        hal_write(REG_AF_LEVEL, 0);
        hal_write(REG_AF_RANGE_DAC, dac);
        modulation_set_transmit_nibble(AF_TRANSMIT_NIBBLE_OFF);
        synth_set_af_range(af_range_bits[range]);
    } else {
        hal_write(REG_AF_LEVEL, dac);
        hal_write(REG_AF_RANGE_DAC, 0);
        modulation_set_transmit_nibble(range_nibbles[range]);
        synth_set_af_range(af_range_bits[0]);
    }
    apply_af_freq();
}

static void apply_af_freq(void)
{
    modulation_state state = {0};

    state.freq = (uint32_t)tx.af_freq;
    state.deviation = 15000u;
    modulation_apply(&state);
}

void tx_format_af_freq_inc(char *out)
{
    put_text(out, tx.af_freq_inc_text);
}

void tx_format_af_level_inc(char *out)
{
    *out = 0;
    if (tx.af_level_inc)
        format_af_level(out, tx.af_level_inc / af_attenuator_factor());
}

uint8_t tx_two_tone(void)
{
    return tx.two_tone;
}

void tx_set_two_tone(uint8_t on)
{
    tx.two_tone = on;
    apply_af_level();
}

void tx_resume(void)
{
    tx.recall_group = tx.group;
    tx.recall_field = tx.field;
    tx.recall_scope = tx.scope_shown;
    tx_enter();
}

void tx_draw_held_readings(void)
{
    tx.mod_outdated = tx.outdated_before;
    draw_readings();
    draw_af_counter();
    tx.mod_outdated = 1;
}

void tx_enter(void)
{
    tx.power_adc = 0;
    tx.power_range = tx.pending_power_range = POWER_RANGE_DEFAULT;
    tx.pad_undecided = 1;
    outdate_modulation();
    tx.new_readings = 0;
    forget_carrier();
    tx.group = tx.recall_group;
    tx.field = tx.recall_field;
    tx.recall_group = GROUP_NONE;
    tx.recall_field = FIELD_NONE;
    tx.entering_inc = 0;
    tx.cursor_shown = 0;
    tx.scope_shown = 0;
    entry_clear();

    modulation_set_transmit(1);
    synth_set_transmit(1);
    level_set_parked(tx.sel); /* whatever level the receiver test had */
    meter_prepare_transmit(1);
    meter_select_range(MOD_RANGE_TOP);
    meter_set_filter_extra(0x03u, 0x02u);
    apply_af_level();
    apply_power_range(POWER_RANGE_DEFAULT);
    apply_scope_gain();

    meter_set_filter((af_filter)tx.filter);
    meter_set_filter_extra(0x03u, tx.mod == MOD_AM ? 0x00u : (tx.mod == MOD_FM ? 0x02u : 0x01u));
    start_passes();
    rfcounter_search_after(RELAYS_SETTLE_US);
    if (tx.manual_recalled) {
        double hz = tx.tuned_hz;
        char *out = put_fixed(tx.manual_text, (uint32_t)(hz / 10.0 + 0.5), 5);
        put_text(out, "MHz");
        tune_receiver(hz);
        tx.manual_recalled = 0;
    }

    draw_static();
    draw_all();
    draw_af_counter();
    if (tx.recall_scope) {
        tx.recall_scope = 0;
        tx.scope_shown = 1;
        scope_show(current_scope_kind(), 1);
    }
}

void tx_leave(void)
{
    modulation_set_transmit(0);
    synth_set_transmit(0);
    synth_set_af_range(0x30u);
    level_set_power_range_bit(1);
    meter_prepare_transmit(0);
}

void tx_poll(uint8_t update_display)
{
    double hz;

    measurement_step();
    if (tx.step != STEP_FIRST && poll_mod_freq() && update_display)
        draw_af_counter();

    if (rfcounter_poll(&hz) && take_counter_reading(hz) && update_display) {
        draw_frequency();
        draw_offset();
    }
    if (tx.retuned && adc_done()) {
        tx.retuned = 0;
        new_modulation(update_display);
    }

    if (tx.new_readings && update_display)
        draw_readings();
    tx.new_readings = 0;
}

static void entry_add(char c)
{
    if (tx.field == FIELD_NONE || tx.entry_len >= ENTRY_SIZE - 1)
        return;
    tx.entry[tx.entry_len++] = c;
    tx.entry[tx.entry_len] = 0;
}

uint8_t tx_set_manual_frequency(const char *entry, uint8_t entry_len, int32_t scale, const char *unit)
{
    int32_t value;

    if (!scale || !parse_entry(entry, entry_len, scale, &value))
        return 0;
    double hz = value * 10.0;
    if (hz < TUNE_MIN_HZ || hz > TUNE_MAX_HZ)
        return 0;
    put_text(put_text(tx.manual_text, entry), unit);
    tx.manual = 1;
    tune_receiver(hz);
    return 1;
}

static void finish_rf_freq(int32_t scale_tenths, const char *unit)
{
    if (!tx_set_manual_frequency(tx.entry, tx.entry_len, scale_tenths, unit))
        return;
    tx.group = GROUP_NONE;
    tx.field = FIELD_NONE;
    entry_clear();
}

static void finish_af_freq(int32_t scale, const char *unit)
{
    int32_t value;

    if (!parse_entry(tx.entry, tx.entry_len, scale, &value))
        return;
    if (tx.entering_inc) {
        if (value > AF_FREQ_MAX) {
            gpib_report_entry_error(ENTRY_ERROR_MOD_FREQ_HIGH);
            return;
        }
        put_text(put_text(tx.af_freq_inc_text, tx.entry), unit);
        tx.af_freq_inc = value;
        tx.entering_inc = 0;
        entry_clear();
        return;
    }
    if (value < AF_FREQ_MIN || value > AF_FREQ_MAX) {
        gpib_report_entry_error(value > AF_FREQ_MAX ? ENTRY_ERROR_MOD_FREQ_HIGH : ENTRY_ERROR_MOD_FREQ_LOW);
        return;
    }
    tx.af_freq = value;
    entry_clear();
    apply_af_level();
}

/* Stores a level as entered, in 0.1 mV: the generator makes up for the attenuator accessory. */
static void store_af_level(double wanted)
{
    int32_t value = af_level_before_attenuator(wanted);

    if (value < 0)
        return;
    if (value > AF_LEVEL_MAX_MV * 10L) {
        gpib_report_entry_error(ENTRY_ERROR_MOD_LEVEL_HIGH);
        return;
    }
    if (tx.entering_inc) {
        tx.af_level_inc = value;
        tx.entering_inc = 0;
    } else {
        tx.af_level = value;
        apply_af_level();
    }
    entry_clear();
}

static void finish_af_level(uint8_t unit_key)
{
    double wanted;

    if (af_level_entry(tx.entry, tx.entry_len, unit_key, &wanted))
        store_af_level(wanted);
}

/* Only the 600 ohm accessory makes dBm a level unit for the AF generator. */
static void finish_af_level_dbm(void)
{
    int32_t tenths_db;

    if (!param_get(PARAM_AF_600_OHM)) {
        gpib_report_entry_error(ENTRY_ERROR_AF_LEVEL_UNIT);
    } else if (parse_entry(tx.entry, tx.entry_len, 10, &tenths_db)) {
        double volts = VOLTS_AT_0DBM_600_OHM * pow(10.0, tenths_db / 200.0);

        store_af_level(volts * 10000.0);
    }
}

static void refresh_af_screen(void);

/* As if that frequency had been typed. */
static void set_manual(uint32_t tens_of_hz)
{
    put_text(put_fixed(tx.manual_text, tens_of_hz, 5), "MHz");
    tx.manual = 1;
    tune_receiver(tens_of_hz * 10.0);
}

/* Without an AF frequency increment, the receiver goes to the middle of the next amateur band,
 * as if that frequency had been typed. */
static void step_band(int8_t direction)
{
    uint32_t middle = ham_band_step((uint32_t)(tx.tuned_hz / 10.0 + 0.5), direction,
                                    (uint32_t)(TUNE_MIN_HZ / 10.0), (uint32_t)(TUNE_MAX_HZ / 10.0));

    if (!middle)
        return;
    set_manual(middle);
}

/* The transmitter's frequency in 10 Hz, typed or measured; 0 if there was none. Still known after
 * the transmitter test is left. */
int32_t tx_frequency(void)
{
    double hz = tx.manual ? tx.tuned_hz : (tx.have_measurement && tx.steady ? carrier_hz() : 0.0);

    return hz >= TUNE_MIN_HZ && hz <= TUNE_MAX_HZ ? (int32_t)floor(hz / 10.0 + 0.5) : 0;
}

void tx_set_frequency(int32_t tens_of_hz)
{
    if (tens_of_hz * 10.0 < TUNE_MIN_HZ || tens_of_hz * 10.0 > TUNE_MAX_HZ)
        return;
    tx.group = GROUP_NONE;
    tx.field = FIELD_NONE;
    tx.entering_inc = 0;
    entry_clear();
    set_manual((uint32_t)tens_of_hz);
    refresh_af_screen();
}

static uint8_t move_af_freq(int32_t delta)
{
    int32_t value = tx.af_freq + delta;

    if (!delta || value < AF_FREQ_MIN || value > AF_FREQ_MAX)
        return 0;
    tx.af_freq = value;
    return 1;
}

static void step_af_freq(int32_t delta)
{
    if (move_af_freq(delta))
        apply_af_level();
}

static void step_af_level(int32_t delta)
{
    int32_t value = tx.af_level + delta;

    if (!delta || value < 0 || value > AF_LEVEL_MAX_MV * 10L)
        return;
    tx.af_level = value;
    apply_af_level();
}

/* One step of the level DAC in the present range; the result lands on a DAC step. */
static uint8_t step_af_level_dac(int8_t direction)
{
    int32_t step = af_tenths_per_count[af_dac_range(tx.af_level)];
    int32_t value = tx.af_level + direction * step;

    if (value < 0 || value > AF_LEVEL_MAX_MV * 10L)
        return 0;
    int32_t divisor = af_tenths_per_count[af_dac_range(value)];

    value = (value + divisor / 2) / divisor * divisor;
    if (direction > 0 && value <= tx.af_level)
        value += divisor; /* from 255.0 mV on, a step is 2.5 mV: 256.0 mV would round back to 255.0 mV */
    tx.af_level = value;
    return 1;
}

static void refresh_af_screen(void)
{
    if (tx.audio)
        tx_audio_draw();
    else
        draw_all();
}

/* The steps of one pass of the main loop one after the other, then the generator and the screen once. */
static uint8_t move_af_level_dac(int32_t steps)
{
    int8_t direction = steps < 0 ? -1 : 1;
    uint8_t moved = 0;

    for (uint32_t i = 0; i < (steps < 0 ? (uint32_t)-steps : (uint32_t)steps); i++)
        moved |= step_af_level_dac(direction);
    return moved;
}

void tx_knob(int32_t steps)
{
    if (tx.group != GROUP_AF || tx.entering_inc)
        return;
    if (tx.field == FIELD_FREQ) {
        int8_t direction = steps < 0 ? -1 : 1;
        uint8_t moved = 0;

        for (uint32_t i = 0; i < (steps < 0 ? (uint32_t)-steps : (uint32_t)steps); i++)
            moved |= move_af_freq(direction * (tx.af_freq < AF_FREQ_FINE_LIMIT ? 1L : 10L));
        if (moved)
            apply_af_level();
    } else if (tx.field == FIELD_LEVEL) {
        if (!move_af_level_dac(steps))
            return;
        apply_af_level();
    } else {
        return;
    }
    refresh_af_screen();
}

static scope_kind current_scope_kind(void)
{
    return tx.mod == MOD_FM ? SCOPE_FM : (tx.mod == MOD_AM ? SCOPE_AM : SCOPE_PM);
}

static void show_bars(void)
{
    tx.scope_shown = 0;
    for (uint8_t row = 15; row <= 31; row++)
        for (uint8_t col = 0; col < SCREEN_COLS; col++)
            screen_put(col, row, ' ');
    apply_scope_gain();
    draw_bars_area();
}

static void toggle_distortion(void)
{
    tx.dist_on = !tx.dist_on;
    tx.dist_passes = 0;
    tx.switching_done = 0;
    if (tx.step == STEP_DIST)
        tx.step = STEP_POWER;
    draw_dist_label();
    if (tx.dist_on) {
        tx.dist_volts_range = tx.dist_pending_volts = MOD_RANGE_TOP;
        tx.dist_notch_range = tx.dist_pending_notch = MOD_RANGE_TOP;
        tx.dist_volts_adc = tx.dist_notch_adc = 0;
        tx.dist_percent = 0.0;
        tx.filter = AF_FILTER_BAND_PASS;
        meter_set_filter(AF_FILTER_BAND_PASS);
        if (!tx.scope_shown)
            draw_dist_bar();
    } else if (!tx.scope_shown) {
        clear_dist_bar();
    }
}

static void apply_scope_gain(void)
{
    meter_set_scope_gain(tx.mod == MOD_PM ? SCOPE_GAIN_PHASE : SCOPE_GAIN_FM_AM);
}

static void select_mod(mod_kind mod)
{
    uint8_t changed = mod != tx.mod;

    tx.mod = mod;
    if (!tx.scope_shown)
        apply_scope_gain();
    tx.mod_filter.primed = 0;
    meter_set_filter_extra(0x03u, mod == MOD_AM ? 0x00u : (mod == MOD_FM ? 0x02u : 0x01u));
    if (changed)
        new_modulation(1);
    if (tx.scope_shown) {
        scope_show(current_scope_kind(), 1);
        return;
    }
    screen_print(MOD_TITLE_COL, BAR_TITLE_ROW, "  ");
    for (uint8_t row = 18; row <= 31; row++)
        for (uint8_t col = MOD_SCALE_COL; col <= MOD_UNIT_COL + 2; col++)
            if (col != BAR_PLUS_COL && col != BAR_MINUS_COL)
                screen_put(col, row, ' ');
    draw_mod_bars();
}

/* Not in the original: AM pressed again from the front panel goes on to USB, LSB and back to AM.
 * The demodulator stays AM throughout. */
void tx_am_key_again(void)
{
    if (tx.mod != MOD_AM) {
        tx.sideband = SIDEBAND_NONE;
        select_mod(MOD_AM);
    } else {
        tx.sideband = tx.sideband == SIDEBAND_NONE ? SIDEBAND_USB
                                                   : (tx.sideband == SIDEBAND_USB ? SIDEBAND_LSB : SIDEBAND_NONE);
        draw_mod_level(); /* the demodulator stays, so no need to wait for the next reading */
    }
    refresh_af_screen();
}

uint8_t tx_key(uint8_t code)
{
    switch (code) {
    case KEY_TX:
        if (tx.manual) {
            tx.manual = 0;
            tx.retune_left = RETUNE_READINGS;
        }
        /* FREQ means the transmitter again, as after entering the test. */
        tx.group = GROUP_NONE;
        tx.field = FIELD_NONE;
        tx.entering_inc = 0;
        entry_clear();
        break;
    case KEY_RF_GEN:
        tx.group = GROUP_RF;
        tx.field = FIELD_FREQ; /* the only one it has here */
        tx.entering_inc = 0;
        entry_clear();
        break;
    case KEY_AF_GEN:
        tx.group = GROUP_AF;
        tx.field = FIELD_NONE;
        tx.entering_inc = 0;
        entry_clear();
        break;
    case KEY_FREQ:
        tx.field = FIELD_FREQ;
        tx.entering_inc = 0;
        entry_clear();
        break;
    case KEY_DELTA_INCR:
        if (tx.group == GROUP_AF && tx.field != FIELD_NONE) {
            tx.entering_inc = 1;
            entry_clear();
        }
        break;
    case KEY_FREQ_UP:
    case KEY_FREQ_DOWN: {
        int8_t direction = code == KEY_FREQ_UP ? 1 : -1;

        if (tx.group == GROUP_AF && tx.af_freq_inc)
            step_af_freq(direction * tx.af_freq_inc);
        else if (!tx.audio)
            step_band(direction);
        break;
    }
    case KEY_LEVEL_UP:
        if (tx.group == GROUP_AF)
            step_af_level(tx.af_level_inc);
        break;
    case KEY_LEVEL_DOWN:
        if (tx.group == GROUP_AF)
            step_af_level(-tx.af_level_inc);
        break;
    case KEY_DISTORTION:
        toggle_distortion();
        break;
    case KEY_SELECT:
        tx.sel = !tx.sel;
        level_set_parked(tx.sel);
        rfcounter_search_after(RELAYS_SETTLE_US);
        draw_external_attenuator();
        /* Another signal, so the measurement starts anew. The conversion that runs is of the old signal, in its range:
         * read in the new range, 6 mW were up to 15 W. */
        tx.power_range = tx.pending_power_range = POWER_RANGE_DEFAULT;
        tx.pad_undecided = 1;
        new_modulation(1);
        if (!tx.scope_shown) {
            for (uint8_t row = 18; row <= 31; row++)
                for (uint8_t col = POWER_SCALE_COL; col <= POWER_UNIT_COL + 2u; col++)
                    screen_put(col, row, ' ');
            draw_power_bar();
        }
        break;
    case KEY_AF_LOW_PASS_300:
        tx.filter = AF_FILTER_LOW_PASS_300;
        meter_set_filter(AF_FILTER_LOW_PASS_300);
        break;
    case KEY_SCOPE:
        if (!tx.scope_shown) {
            tx.scope_shown = 1;
            scope_show(current_scope_kind(), 1);
        }
        break;
    case KEY_BAR_CHART:
        if (tx.scope_shown)
            show_bars();
        break;
    case KEY_SCOPE_VERT_EXPAND:
    case KEY_SCOPE_VERT_COMPRESS:
        if (tx.scope_shown)
            scope_step_vertical(code == KEY_SCOPE_VERT_COMPRESS ? 1 : -1);
        break;
    case KEY_SCOPE_HORIZ_EXPAND:
    case KEY_SCOPE_HORIZ_COMPRESS:
        if (tx.scope_shown)
            scope_step_timebase(code == KEY_SCOPE_HORIZ_COMPRESS ? 1 : -1);
        break;
    case KEY_SCOPE_REPEAT:
    case KEY_SCOPE_SINGLE:
        if (tx.scope_shown)
            scope_set_single_sweep(code == KEY_SCOPE_SINGLE);
        break;
    case KEY_LEVEL:
        if (tx.group == GROUP_AF) {
            tx.field = FIELD_LEVEL;
            tx.entering_inc = 0;
            entry_clear();
        }
        break;
    case KEY_0: entry_add('0'); break;
    case KEY_1: entry_add('1'); break;
    case KEY_2: entry_add('2'); break;
    case KEY_3: entry_add('3'); break;
    case KEY_4: entry_add('4'); break;
    case KEY_5: entry_add('5'); break;
    case KEY_6: entry_add('6'); break;
    case KEY_7: entry_add('7'); break;
    case KEY_8: entry_add('8'); break;
    case KEY_9: entry_add('9'); break;
    case KEY_POINT: entry_add('.'); break;
    case KEY_MINUS: entry_add('-'); break;
    case KEY_DELETE:
        if (tx.entry_len)
            tx.entry[--tx.entry_len] = 0;
        break;
    case KEY_MHZ:
        /* After AF GEN too: the AF generator has no MHz, so the transmitter is meant. */
        if (tx.field == FIELD_FREQ && !tx.audio && !tx.entering_inc && tx.entry_len)
            finish_rf_freq(100000L, "MHz");
        else if (tx.field == FIELD_LEVEL && tx.entry_len)
            finish_af_level(KEY_MHZ);
        break;
    case KEY_KHZ:
        if (tx.field == FIELD_FREQ && tx.group != GROUP_AF && tx.entry_len)
            finish_rf_freq(100L, "kHz");
        else if (tx.field == FIELD_FREQ && tx.entry_len)
            finish_af_freq(10000L, "kHz");
        else if (tx.field == FIELD_LEVEL && tx.entry_len)
            finish_af_level(KEY_KHZ);
        break;
    case KEY_HZ:
        if (tx.field == FIELD_FREQ && tx.group == GROUP_AF && tx.entry_len)
            finish_af_freq(10L, "Hz");
        else if (tx.field == FIELD_LEVEL && tx.entry_len)
            finish_af_level(KEY_HZ);
        break;
    case KEY_DBM:
        if (tx.field == FIELD_LEVEL && tx.group == GROUP_AF && tx.entry_len)
            finish_af_level_dbm();
        break;
    case KEY_FM:
        tx.sideband = SIDEBAND_NONE;
        select_mod(MOD_FM);
        break;
    case KEY_AM_PERCENT:
        tx.sideband = SIDEBAND_NONE;
        select_mod(MOD_AM);
        break;
    case KEY_PM:
        tx.sideband = SIDEBAND_NONE;
        select_mod(MOD_PM);
        break;
    case KEY_AF_BAND_PASS:
        tx.filter = AF_FILTER_BAND_PASS;
        meter_set_filter(AF_FILTER_BAND_PASS);
        break;
    case KEY_AF_LOW_PASS:
        tx.filter = tx.filter == AF_FILTER_LOW_PASS_50K ? AF_FILTER_LOW_PASS_300 : AF_FILTER_LOW_PASS_50K;
        meter_set_filter((af_filter)tx.filter);
        break;
    default:
        return 0;
    }
    refresh_af_screen();
    return 1;
}

/* ---- audio test ---------------------------------------------------------------------- */

void tx_audio_begin(void)
{
    tx.audio = 1;
    tx.group = GROUP_AF;
    tx.field = tx.recall_field; /* set when the settings come from a store */
    tx.recall_group = GROUP_NONE;
    tx.recall_field = FIELD_NONE;
    tx.entering_inc = 0;
    tx.cursor_shown = 0;
    entry_clear();
    modulation_set_transmit(1);
    synth_set_transmit(1);
    level_set_parked(0);
    apply_af_level();
}

void tx_audio_end(void)
{
    tx.audio = 0;
    tx_leave();
}

uint8_t tx_audio_key(uint8_t code)
{
    switch (code) {
    case KEY_FREQ:
    case KEY_LEVEL:
    case KEY_DELTA_INCR:
    case KEY_FREQ_UP:
    case KEY_FREQ_DOWN:
    case KEY_LEVEL_UP:
    case KEY_LEVEL_DOWN:
    case KEY_0:
    case KEY_1:
    case KEY_2:
    case KEY_3:
    case KEY_4:
    case KEY_5:
    case KEY_6:
    case KEY_7:
    case KEY_8:
    case KEY_9:
    case KEY_POINT:
    case KEY_MINUS:
    case KEY_DELETE:
    case KEY_MHZ:
    case KEY_KHZ:
    case KEY_HZ:
    case KEY_DBM:
        tx_key(code);
        return 1;
    default:
        return 0;
    }
}

void tx_audio_draw(void)
{
    char text[20];
    uint8_t freq_field = tx.field == FIELD_FREQ;
    uint8_t level_field = tx.field == FIELD_LEVEL;

    screen_print_reverse(0, AUDIO_FREQ_ROW, "AF");
    screen_print_reverse(3, AUDIO_FREQ_ROW, "GEN");
    for (uint8_t col = AUDIO_FREQ_LABEL_COL; col < AUDIO_FREQ_LABEL_COL + 4u; col++)
        screen_put(col, AUDIO_FREQ_ROW - 1u, ' ');
    if (freq_field)
        screen_print_reverse(AUDIO_FREQ_LABEL_COL, AUDIO_FREQ_ROW, "FREQ");
    else
        screen_print(AUDIO_FREQ_LABEL_COL, AUDIO_FREQ_ROW, "FREQ");
    screen_print(AUDIO_COLON_COL, AUDIO_FREQ_ROW, ":");

    for (uint8_t col = AUDIO_LEVEL_LABEL_COL; col < AUDIO_LEVEL_LABEL_COL + 5u; col++)
        screen_put(col, AUDIO_LEVEL_ROW - 1u, ' ');
    if (level_field)
        screen_print_reverse(AUDIO_LEVEL_LABEL_COL, AUDIO_LEVEL_ROW, "LEVEL");
    else
        screen_print(AUDIO_LEVEL_LABEL_COL, AUDIO_LEVEL_ROW, "LEVEL");
    screen_print(AUDIO_COLON_COL, AUDIO_LEVEL_ROW, ":");

    if (tx.entry_len && freq_field && !tx.entering_inc) {
        print_field(AUDIO_VALUE_COL, AUDIO_FREQ_ROW, tx.entry, AUDIO_VALUE_WIDTH);
    } else {
        put_audio_freq(text, (uint32_t)tx.af_freq);
        print_field(AUDIO_VALUE_COL, AUDIO_FREQ_ROW, text, AUDIO_VALUE_WIDTH);
        readings_set(READING_AF_GEN_FREQ, text);
    }
    if (tx.entry_len && level_field && !tx.entering_inc) {
        print_field(AUDIO_VALUE_COL, AUDIO_LEVEL_ROW, tx.entry, AUDIO_VALUE_WIDTH);
    } else {
        format_shown_af_level(text, tx.af_level);
        print_field(AUDIO_VALUE_COL, AUDIO_LEVEL_ROW, text, AUDIO_VALUE_WIDTH);
        if (tx_af_attenuator())
            screen_print_reverse(AUDIO_ACCESSORY_COL, AUDIO_LEVEL_ROW, "A");
        readings_set(READING_AF_GEN_LEVEL, text);
    }

    for (uint8_t i = 0; i < 2u; i++) {
        uint8_t row = i ? AUDIO_LEVEL_ROW : AUDIO_FREQ_ROW;
        uint8_t this_field = i ? FIELD_LEVEL : FIELD_FREQ;

        for (uint8_t col = AUDIO_INC_COL; col < AUDIO_INC_COL + 3u; col++)
            screen_put(col, (uint8_t)(row - 1u), ' ');
        if (tx.entering_inc && tx.field == this_field)
            screen_print_reverse(AUDIO_INC_COL, row, "INC");
        else
            screen_print(AUDIO_INC_COL, row, "INC");
        screen_print(AUDIO_INC_COL + 3u, row, ":");
    }
    if (tx.entering_inc && tx.field == FIELD_FREQ)
        print_field(AUDIO_INC_VALUE_COL, AUDIO_FREQ_ROW, tx.entry, AUDIO_INC_WIDTH);
    else
        print_field(AUDIO_INC_VALUE_COL, AUDIO_FREQ_ROW, tx.af_freq_inc_text, AUDIO_INC_WIDTH);
    if (tx.entering_inc && tx.field == FIELD_LEVEL) {
        print_field(AUDIO_INC_VALUE_COL, AUDIO_LEVEL_ROW, tx.entry, AUDIO_INC_WIDTH);
    } else if (tx.af_level_inc) {
        format_af_level(text, tx.af_level_inc / af_attenuator_factor());
        print_field(AUDIO_INC_VALUE_COL, AUDIO_LEVEL_ROW, text, AUDIO_INC_WIDTH);
    } else {
        print_field(AUDIO_INC_VALUE_COL, AUDIO_LEVEL_ROW, "", AUDIO_INC_WIDTH);
    }

    for (uint8_t col = AUDIO_TWO_TONE_COL; col < AUDIO_TWO_TONE_COL + 2u; col++) {
        screen_put(col, AUDIO_TWO_TONE_ROW - 1u, ' ');
        screen_put(col, AUDIO_TWO_TONE_ROW, ' ');
    }
    if (tx.two_tone)
        screen_print_reverse(AUDIO_TWO_TONE_COL, AUDIO_TWO_TONE_ROW, "2T");

    if (tx.cursor_shown)
        screen_put(tx.cursor_col, tx.cursor_row, ' ');
    tx.cursor_shown = 0;
    if (tx.entry_len) {
        tx.cursor_col = (uint8_t)((tx.entering_inc ? AUDIO_INC_VALUE_COL : AUDIO_VALUE_COL) + tx.entry_len);
        tx.cursor_row = (uint8_t)((tx.field == FIELD_FREQ ? AUDIO_FREQ_ROW : AUDIO_LEVEL_ROW) + 1u);
        screen_put(tx.cursor_col, tx.cursor_row, SCREEN_CURSOR);
        tx.cursor_shown = 1;
    }
}

/* ---- duplex -------------------------------------------------------------------------- */

#define DUPLEX_VALUE_COL 28u
#define DUPLEX_FREQ_COL 27u
#define DUPLEX_VALUE_WIDTH 12u
#define DUPLEX_ROW_FREQ 3u
#define DUPLEX_ROW_POWER 5u
#define DUPLEX_ROW_MOD_FREQ 7u
#define DUPLEX_ROW_MOD_LEVEL 9u
#define DUPLEX_ROW_FILTER 11u
#define DUPLEX_ROW_AF_FREQ 13u
#define DUPLEX_ROW_AF_LEVEL 15u
#define DUPLEX_LABEL_FREQ_COL 22u
#define DUPLEX_LABEL_AF_COL 20u
#define DUPLEX_PORT_COL 16u
#define DUPLEX_BNC_COL 13u
#define DUPLEX_N_COL 38u
#define DUPLEX_POWER_BAR_COL 21u
#define DUPLEX_POWER_SCALE_COL 18u
#define DUPLEX_POWER_UNIT_COL 23u
#define DUPLEX_POWER_TITLE_COL 19u
#define DUPLEX_MOD_BAR_COL 29u
#define DUPLEX_MOD_NEG_BAR_COL 31u
#define DUPLEX_MOD_SCALE_COL 26u
#define DUPLEX_MOD_UNIT_COL 32u
#define DUPLEX_MOD_TITLE_COL 29u
#define DUPLEX_PLUS_COL 27u
#define DUPLEX_MINUS_COL 33u
#define DUPLEX_PEAK_LEFT_FIRST_COL 25u
#define DUPLEX_PEAK_LEFT_LAST_COL 28u
#define DUPLEX_PEAK_RIGHT_COL 32u
#define DUPLEX_CYCLES_PER_SIDE 2u
#define DUPLEX_FILTER_FM 0x02u
#define DUPLEX_FILTER_AM 0x00u
#define DUPLEX_FILTER_PM 0x01u
#define DUPLEX_SEPARATOR 0x3Fu
#define DUPLEX_SEPARATOR_COL 19u
#define DUPLEX_LAST_FRAME_ROW 13u

static uint8_t duplex_on_transmitter, duplex_passes, duplex_counting;

/* A turn has one pass, and with it one step of each range. The transmitter's first turn, also with another demodulator
 * or on another frequency, goes on until there is a reading of the modulation and the power range stands, but not for
 * longer than DUPLEX_FIRST_TURN_MS, for the receiver has to be measured too. */
#define DUPLEX_FIRST_TURN_MS 1500u
static uint8_t duplex_first_turn;
static uint32_t duplex_turn_at;
/* The change from AF INPUT to the demodulator gives a jump that lasts 10 to 20 ms. The peak detectors would hold it for
 * seconds, as up to 1.9 kHz of deviation, so they stay off until it is over. The original has them on from the start. */
#define DUPLEX_SWITCHING_MS 20u
static uint8_t duplex_peaks_off;

/* A very weak transmitter is counted wrong, each time with another result. So the first reading shown is one that
 * agrees with the last or with the receiver's frequency, or the third. This many are left until then, 0 from the first
 * one shown. */
static uint8_t duplex_unproven;

/* What the transmitter test finds again after DUPLEX or a self test. */
static uint8_t duplex_running, saved_manual;
static double saved_tuned_hz;
static mod_kind saved_mod;
static uint8_t saved_sel, saved_sideband, saved_dist_on;
static char saved_manual_text[sizeof tx.manual_text];

static void duplex_draw_mod_bars(void)
{
    init_mod_bars(DUPLEX_MOD_TITLE_COL, DUPLEX_MOD_BAR_COL, DUPLEX_MOD_SCALE_COL, DUPLEX_MOD_UNIT_COL,
                  DUPLEX_MOD_NEG_BAR_COL);
}

/* The place of LEVEL and those beside the bars; empty until the first reading of its own. */
static void duplex_draw_modulation(void)
{
    char text[20] = "";

    if (!tx.mod_outdated) {
        format_mod_level(text);
        readings_set(READING_MOD_LEVEL, text);
    }
    print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_MOD_LEVEL, text, DUPLEX_VALUE_WIDTH);
    draw_peak_values_at(DUPLEX_PEAK_LEFT_FIRST_COL, DUPLEX_PEAK_LEFT_LAST_COL, DUPLEX_PEAK_RIGHT_COL);
}

static void duplex_draw_static(void)
{
    screen_print(17, 0, "DUPLEX");
    for (uint8_t col = 17; col < 23; col++)
        screen_put(col, 1, SCREEN_UNDERLINE);
    screen_print(4, 1, "RECEIVER");
    screen_print(26, 1, "TRANSMITTER");
    for (uint8_t col = 4; col < 12; col++)
        screen_put(col, 2, SCREEN_UNDERLINE);
    for (uint8_t col = 26; col < 37; col++)
        screen_put(col, 2, SCREEN_UNDERLINE);
    for (uint8_t row = 2; row <= DUPLEX_LAST_FRAME_ROW; row++)
        screen_put(DUPLEX_SEPARATOR_COL, row, DUPLEX_SEPARATOR);
    screen_print(DUPLEX_LABEL_FREQ_COL + 4u, DUPLEX_ROW_FREQ, ":");
    screen_print(21, DUPLEX_ROW_POWER, "POWER:");
    screen_print(DUPLEX_LABEL_FREQ_COL, DUPLEX_ROW_MOD_FREQ, "FREQ:");
    screen_print(21, DUPLEX_ROW_MOD_LEVEL, "LEVEL:");
    screen_print(20, DUPLEX_ROW_FILTER, "FILTER:");
    screen_print(DUPLEX_LABEL_AF_COL + 6u, DUPLEX_ROW_AF_FREQ, ":");

    screen_put(DUPLEX_PLUS_COL, BAR_SIGN_ROW, '+');
    screen_put(DUPLEX_MINUS_COL, BAR_SIGN_ROW, '-');
    screen_print(DUPLEX_POWER_TITLE_COL, BAR_TITLE_ROW, "POWER");
    bargraph_init(&power_bar, DUPLEX_POWER_BAR_COL, DUPLEX_POWER_BAR_COL + 1, DUPLEX_POWER_SCALE_COL,
                  DUPLEX_POWER_UNIT_COL, BAR_SCALE_30, 13u, 0);
    duplex_draw_mod_bars();
    duplex_draw_modulation();
}

static void duplex_draw_counter(void)
{
    char text[20];

    format_mod_freq(text);
    print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_MOD_FREQ, text, DUPLEX_VALUE_WIDTH);
    readings_set(READING_MOD_FREQ, text);
}

static mod_kind duplex_kind(uint8_t kind)
{
    return kind == MOD_AM ? MOD_AM : (kind == MOD_PM ? MOD_PM : MOD_FM);
}

static uint8_t duplex_filter(void)
{
    return tx.mod == MOD_FM ? DUPLEX_FILTER_FM : (tx.mod == MOD_PM ? DUPLEX_FILTER_PM : DUPLEX_FILTER_AM);
}

static void duplex_go_transmitter(void);

static void duplex_new_modulation(uint8_t update_display)
{
    outdate_modulation();
    afcounter_new_signal();
    if (update_display) {
        clear_modulation_readings();
        duplex_draw_modulation();
        duplex_draw_counter();
    }
    if (tx.receiver_moves)
        return; /* the turns go on, and the next call comes when it is there */
    duplex_first_turn = 1;
    if (duplex_on_transmitter)
        duplex_go_transmitter(); /* this turn has peaks of the signal before */
}

void tx_duplex_set_modulation(uint8_t kind_value)
{
    mod_kind kind = duplex_kind(kind_value);

    if (kind == tx.mod)
        return;
    tx.mod = kind;
    meter_set_filter_extra(0x03u, duplex_filter());
    duplex_draw_mod_bars();
    duplex_new_modulation(1);
}

static void duplex_apply_af(void)
{
    uint8_t range = af_dac_range(tx.af_level);

    hal_write(REG_AF_LEVEL, 0);
    hal_write(REG_AF_RANGE_DAC, af_dac_count(tx.af_level, range));
    synth_set_af_range(af_range_bits[range]);
}

static void duplex_go_transmitter(void)
{
    duplex_on_transmitter = 1;
    duplex_passes = duplex_counting = duplex_peaks_off = 0;
    duplex_turn_at = hal_millis();
    meter_duplex_measure_transmitter(tx.pending_peak_range);
    if (duplex_first_turn) {
        start_passes();
        return;
    }
    duplex_peaks_off = 1;
    tx.step = STEP_AUX;
    adc_start(ADC_AUX);
}

static uint8_t duplex_turn_goes_on(void)
{
    uint8_t receiver_comes = tx.receiver_moves && tx.power_adc >= POWER_PRESENT_COUNTS;

    return (duplex_first_turn || receiver_comes) && (tx.mod_outdated || next_power_range() != tx.power_range)
           && (uint32_t)(hal_millis() - duplex_turn_at) < DUPLEX_FIRST_TURN_MS;
}

static void duplex_go_receiver(void)
{
    duplex_on_transmitter = duplex_counting = 0;
    duplex_passes = duplex_first_turn = 0;
    meter_duplex_measure_receiver();
}

void tx_duplex_begin(uint8_t mod_kind_value)
{
    if (!duplex_running) {
        duplex_running = 1;
        saved_manual = tx.manual;
        saved_tuned_hz = tx.tuned_hz;
        saved_mod = tx.mod;
        saved_sel = tx.sel;
        saved_sideband = tx.sideband;
        saved_dist_on = tx.dist_on;
        memcpy(saved_manual_text, tx.manual_text, sizeof saved_manual_text);
        tx.manual = 0;
        if (tx.manual_recalled && !tx.selftest)
            tune_receiver(tx.tuned_hz); /* RECALL only notes it, and follow_transmitter takes it for tuned */
    }
    tx.mod = duplex_kind(mod_kind_value);
    tx.sideband = SIDEBAND_NONE;
    tx.dist_on = 0;
    tx.scope_shown = 0;
    tx.sel = 1;
    outdate_modulation();
    tx.peak_range = tx.pending_peak_range = MOD_RANGE_TOP;
    tx.power_adc = 0;
    tx.power_range = tx.pending_power_range = POWER_RANGE_DEFAULT;
    tx.pad_undecided = 1;
    tx.mod_filter.primed = 0;
    tx.new_readings = 0;
    forget_carrier();
    duplex_unproven = RETUNE_READINGS;
    tx.switching_done = 0;
    meter_prepare_transmit(1);
    meter_set_scope_gain_following(0);
    meter_set_filter_extra(0x03u, duplex_filter());
    duplex_apply_af();
    rfcounter_search_after(RELAYS_SETTLE_US);
    duplex_draw_static();
    duplex_draw_counter();
    duplex_go_receiver();
    duplex_first_turn = 1;
}

void tx_selftest_begin(void)
{
    tx.selftest = 1;
    tx_duplex_begin(2u);
    tx_duplex_set_one_port(1);
    /* Without the 20 dB pad, which would keep the first signal from the RF counter. */
    tx.power_range = tx.pending_power_range = POWER_RANGE_NO_PAD;
    apply_power_range(POWER_RANGE_NO_PAD);
    tx.pad_undecided = tx.receiver_moves = duplex_first_turn = 0;
    duplex_go_transmitter();
}

void tx_selftest_end(void)
{
    forget_carrier(); /* that was the generator, not a transmitter */
    tx.selftest = 0;
    tx_duplex_end();
}

void tx_selftest_measure(double hz)
{
    tune_receiver(hz);
    rfcounter_start();
}

void tx_selftest_count(void)
{
    forget_carrier();
    rfcounter_start();
}

void tx_selftest_demod(uint8_t kind)
{
    static const mod_kind kinds[] = {MOD_FM, MOD_AM, MOD_PM};
    static const uint8_t filters[] = {0x02u, 0x00u, 0x01u};

    tx.mod = kinds[kind];
    tx.sideband = SIDEBAND_NONE;
    tx.mod_filter.primed = 0;
    meter_set_filter_extra(0x03u, filters[kind]);
}

double tx_selftest_power_mw(void)
{
    return tx.power_mw;
}

double tx_selftest_mod_level(void)
{
    return tx.mod_level;
}

void tx_duplex_set_one_port(uint8_t one_port)
{
    tx.duplex_one_port = one_port;
}

void tx_duplex_end(void)
{
    tx.duplex_one_port = 0;
    duplex_running = 0;
    tx.manual = saved_manual;
    memcpy(tx.manual_text, saved_manual_text, sizeof saved_manual_text);
    tx.tuned_hz = saved_tuned_hz;
    if (tx.tuned_hz > 0.0)
        tune_receiver(tx.tuned_hz); /* it stands where DUPLEX or the self test needed it */
    tx.mod = saved_mod;
    tx.sel = saved_sel;
    tx.sideband = saved_sideband;
    tx.dist_on = saved_dist_on;
    meter_set_scope_gain_following(1);
}

static void duplex_draw_readings(void)
{
    char text[20];
    const char *unit = format_power(text, tx.power_mw);

    print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_POWER, text, DUPLEX_VALUE_WIDTH);
    readings_set(READING_POWER, text);
    duplex_draw_modulation();
    bargraph_update(&power_bar, tx.power_mw, unit);
    if (tx.mod_outdated)
        return;
    bargraph_update(&mod_bar, tx.mod_peak_pos, mod_bar_unit());
    bargraph_update_mirrored(&mod_neg_bar, &mod_bar, tx.mod_peak_neg);
}

void tx_duplex_draw_held_readings(void)
{
    tx.mod_outdated = tx.outdated_before;
    duplex_draw_readings();
    duplex_draw_counter();
    tx.mod_outdated = 1;
}

uint8_t tx_duplex_poll(uint8_t update_display)
{
    uint8_t receiver_results = 0;
    double hz;

    /* MOD FREQ is the transmitter's: in the receiver half the counter has AF INPUT. Counting starts when the
     * analog circuits have settled (EE00 bit 2), which STEP_AUX waits for, as in the original. The self test
     * stays with the transmitter and counts all the time. */
    if (tx.selftest || duplex_counting) {
        if (poll_mod_freq() && update_display)
            duplex_draw_counter();
    } else if (duplex_on_transmitter && tx.step != STEP_AUX && tx.step != STEP_FIRST) {
        afcounter_restart();
        duplex_counting = 1;
    }
    if (rfcounter_poll(&hz) && take_counter_reading(hz)) {
        if (duplex_unproven)
            duplex_unproven = tx.steady || receiver_is_on(hz) ? 0u : (uint8_t)(duplex_unproven - 1u);
        if (!tx.manual && !duplex_unproven && update_display) {
            char text[20];

            format_rf_tens(text, hz);
            print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_FREQ, text, DUPLEX_VALUE_WIDTH);
            readings_set(READING_RF_COUNTER, text);
        }
    }

    if (tx.retuned && !tx.selftest && adc_done()) {
        tx.retuned = 0;
        duplex_new_modulation(update_display);
    }

    if (duplex_on_transmitter) {
        uint8_t before = tx.step;

        if (!tx.selftest)
            tx.mod_filter.primed = 0; /* one reading per turn is too slow to smooth, as in the original */
        if (duplex_peaks_off && (uint32_t)(hal_millis() - duplex_turn_at) > DUPLEX_SWITCHING_MS) {
            duplex_peaks_off = 0;
            meter_set_peak_hold(tx.receiver_moves); /* from here on the circuits settle once more */
        }
        measurement_step();
        if (tx.new_readings && update_display)
            duplex_draw_readings();
        tx.new_readings = 0;
        /* The self test has no receiver to measure, and its readings need the time to settle. */
        if (before != STEP_PEAK_POS && tx.step == STEP_PEAK_POS && ++duplex_passes >= DUPLEX_CYCLES_PER_SIDE
            && !tx.selftest && !duplex_turn_goes_on()) {
            if (duplex_counting && afcounter_finish() && update_display)
                duplex_draw_counter();
            duplex_go_receiver();
        }
    } else {
        receiver_results = meter_poll();
        if (receiver_results && ++duplex_passes == DUPLEX_CYCLES_PER_SIDE)
            duplex_go_transmitter();
    }
    return receiver_results;
}

void tx_duplex_draw(uint8_t one_port, uint8_t filter, uint8_t af_selected, uint8_t freq_selected, uint8_t field,
                    const char *entry, uint8_t entry_len)
{
    char text[20];
    uint8_t typing_freq = freq_selected && entry_len;
    uint8_t level_selected = af_selected && field == FIELD_LEVEL;

    for (uint8_t col = DUPLEX_LABEL_FREQ_COL; col < DUPLEX_LABEL_FREQ_COL + 4u; col++)
        screen_put(col, DUPLEX_ROW_FREQ - 1u, ' ');
    if (freq_selected)
        screen_print_reverse(DUPLEX_LABEL_FREQ_COL, DUPLEX_ROW_FREQ, "FREQ");
    else
        screen_print(DUPLEX_LABEL_FREQ_COL, DUPLEX_ROW_FREQ, "FREQ");

    if (typing_freq) {
        print_field(DUPLEX_FREQ_COL, DUPLEX_ROW_FREQ, entry, DUPLEX_VALUE_WIDTH);
    } else if (tx.manual) {
        print_field(DUPLEX_FREQ_COL, DUPLEX_ROW_FREQ, tx.manual_text, DUPLEX_VALUE_WIDTH);
    } else if (tx.have_measurement && !duplex_unproven) {
        format_rf_tens(text, tx.measured_hz);
        print_field(DUPLEX_FREQ_COL, DUPLEX_ROW_FREQ, "", DUPLEX_VALUE_WIDTH);
        print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_FREQ, text, DUPLEX_VALUE_WIDTH);
    } else {
        print_field(DUPLEX_FREQ_COL, DUPLEX_ROW_FREQ, "", DUPLEX_VALUE_WIDTH);
    }

    readings_set(READING_FILTER,
                 print_filter_name(DUPLEX_VALUE_COL, DUPLEX_ROW_FILTER, DUPLEX_VALUE_WIDTH, filter, "15kHz LP"));

    for (uint8_t col = DUPLEX_LABEL_AF_COL; col < DUPLEX_LABEL_AF_COL + 6u; col++)
        screen_put(col, DUPLEX_ROW_AF_FREQ - 1u, ' ');
    if (af_selected) {
        screen_print_reverse(DUPLEX_LABEL_AF_COL, DUPLEX_ROW_AF_FREQ, "AF");
        screen_print_reverse(DUPLEX_LABEL_AF_COL + 3u, DUPLEX_ROW_AF_FREQ, "GEN");
    } else {
        screen_print(DUPLEX_LABEL_AF_COL, DUPLEX_ROW_AF_FREQ, "AF GEN");
    }
    put_audio_freq(text, (uint32_t)tx.af_freq);
    print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_AF_FREQ, text, DUPLEX_VALUE_WIDTH);
    for (uint8_t col = DUPLEX_VALUE_COL; col < DUPLEX_VALUE_COL + 7u; col++)
        screen_put(col, DUPLEX_ROW_AF_LEVEL - 1u, ' ');
    if (level_selected && entry_len) {
        print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_AF_LEVEL, entry, DUPLEX_VALUE_WIDTH);
    } else {
        format_shown_af_level(text, tx.af_level);
        print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_AF_LEVEL, "", DUPLEX_VALUE_WIDTH);
        for (uint8_t i = 0; text[i]; i++) {
            char single[2] = {text[i], 0};

            if (level_selected && ((text[i] >= '0' && text[i] <= '9') || text[i] == '.' || text[i] == '-'))
                screen_print_reverse((uint8_t)(DUPLEX_VALUE_COL + i), DUPLEX_ROW_AF_LEVEL, single);
            else
                screen_print((uint8_t)(DUPLEX_VALUE_COL + i), DUPLEX_ROW_AF_LEVEL, single);
        }
        readings_set(READING_AF_GEN_LEVEL, text);
    }

    if (one_port) {
        screen_print(DUPLEX_BNC_COL, 1, "   ");
        screen_print(DUPLEX_BNC_COL, 0, "   ");
        screen_print(DUPLEX_N_COL, 1, " ");
        screen_print(DUPLEX_N_COL, 0, " ");
    } else {
        screen_print_reverse(DUPLEX_BNC_COL, 1, "BNC");
        screen_print_reverse(DUPLEX_N_COL, 1, "N");
    }
    screen_print_reverse(DUPLEX_PORT_COL, DUPLEX_ROW_AF_LEVEL, one_port ? "ONE PORT" : "TWO PORT");
    screen_put(DUPLEX_SEPARATOR_COL, DUPLEX_ROW_AF_LEVEL - 1u, DUPLEX_SEPARATOR);
}

uint8_t tx_duplex_set_af_level(const char *entry, uint8_t entry_len, uint8_t unit_key)
{
    double wanted;
    int32_t value;

    if (!af_level_entry(entry, entry_len, unit_key, &wanted))
        return 0;
    value = af_level_before_attenuator(wanted);
    if (value < 0 || value > AF_LEVEL_MAX_MV * 10L)
        return 0;
    tx.af_level = value;
    duplex_apply_af();
    return 1;
}

void tx_duplex_set_af_level_value(int32_t tenths_mv)
{
    tx.af_level = af_level_recalled(tenths_mv);
}

int32_t tx_duplex_af_level(void)
{
    return tx.af_level;
}

uint8_t tx_duplex_knob_af_level(int32_t steps)
{
    if (!move_af_level_dac(steps))
        return 0;
    duplex_apply_af();
    return 1;
}

double tx_measured_hz(void)
{
    return tx.have_measurement ? tx.measured_hz : 0.0;
}
