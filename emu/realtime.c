/*
 * The real-time model: what the firmware must wait for takes its time, and what it programs has its
 * effect. docs/architecture.md gives an overview and what is left out or assumed.
 *
 * Nothing runs by itself. Whenever the firmware reads or writes an I/O register, or an input signal
 * changes, the model first works out what happened since the last time.
 */
#include <math.h>
#include <string.h>

#include "machine_internal.h"

#define TICKS(us) ((uint64_t)((us) * (MACHINE_CPU_HZ / 1e6)))   /* microseconds in T-states */

/* ---- the same random numbers in every run with the same seed ------------------------------ */

#define RANDOM_WARM_UP 16u

static uint32_t random_bits(realtime_model *rt)
{
    uint32_t x = rt->random; /* xorshift32 */

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return rt->random = x;
}

static uint32_t random_below(realtime_model *rt, uint32_t limit)
{
    return (random_bits(rt) >> 8) % limit;
}

static double random_between(realtime_model *rt, double low, double high)
{
    return low + (high - low) * (random_bits(rt) / 4294967296.0);
}

/* ---- dividers of the RF synthesizer (E001) ------------------------------------------------- */

/*
 * Two HEF4751V divide the oscillator, each behind a FIFO (40105) of its own: seven coarse and seven
 * fine digits. A digit waits on the data lines while the shift line of its FIFO rises. The enable
 * starts a read cycle at the next edge of the 5 kHz programme clock: eight clocks take seven digits
 * from each FIFO and leave the seventh at its output, where the next cycle drops it. So the FIFOs
 * must hold one digit more than a frequency has before the first load, and an enable that lasts into
 * the next cycle puts every later load one cycle out of step.
 *
 * The lines come from open-collector outputs with pull-ups of 2.7 kohm to 9 V and 1 nF each. Assumed:
 * a line needs three time constants, so a pulse or a pause shorter than that does not get through.
 */
#define CHAIN_CLOCK_T TICKS(200)
#define CHAIN_LINE_T TICKS(8)
#define CHAIN_REST_STATE 6u     /* the read cycle waits here for the enable */
#define CHAIN_STATES 8u
#define CHAIN_DATA 0x0Fu
#define CHAIN_SHIFT(half) (0x10u << (half)) /* low in the register shifts a digit in */
#define CHAIN_ENABLE 0x40u      /* low in the register enables the read cycle */
#define CHAIN_MASK 0x7Fu
#define COARSE 0
#define FINE 1

static void chain_power_on(machine *m)
{
    realtime_model *rt = &m->rt;
    divider_chain *c = &rt->chain;

    for (int h = 0; h < 2; h++) {
        chain_half *half = &c->half[h];

        for (int i = 0; i < CHAIN_FIFO_SIZE; i++)
            half->fifo[i] = (uint8_t)random_below(rt, 16);
        half->waiting = (uint8_t)random_below(rt, CHAIN_FIFO_SIZE + 1);
        half->out = half->waiting ? half->fifo[0] : (uint8_t)random_below(rt, 16);
        for (int i = 0; i < CHAIN_DIGITS; i++)
            half->digit[i] = (uint8_t)random_below(rt, 16);
    }
    c->state = (uint8_t)random_below(rt, CHAIN_STATES);
    c->clock_at = m->cpu.cycles + 1u + random_below(rt, (uint32_t)CHAIN_CLOCK_T);
    c->written = c->lines = reg(m, REG_SYNTH_DATA) & CHAIN_MASK;
}

static void chain_clock(realtime_model *rt)
{
    divider_chain *c = &rt->chain;

    if (c->state != CHAIN_REST_STATE) {
        for (int h = 0; h < 2; h++) {
            chain_half *half = &c->half[h];

            if (half->waiting)
                memmove(half->fifo, half->fifo + 1, --half->waiting);
            if (half->waiting)
                half->out = half->fifo[0];
        }
        c->state = (uint8_t)((c->state + 1u) % CHAIN_STATES);
    } else if (!(c->lines & CHAIN_ENABLE)) {
        c->state = CHAIN_REST_STATE + 1u;
        rt->counts.synth_cycles++;
    } else {
        return;
    }
    if (c->state < CHAIN_DIGITS)
        for (int h = 0; h < 2; h++)
            c->half[h].digit[c->state] = c->half[h].out;
    rt->signal_valid = false;
}

static void chain_shift_in(realtime_model *rt, chain_half *half, uint8_t digit)
{
    if (half->waiting == CHAIN_FIFO_SIZE) {
        rt->counts.synth_digits_lost++;
        return;
    }
    half->fifo[half->waiting++] = digit;
    if (half->waiting == 1u) { /* falls through to the output */
        half->out = digit;
        if (rt->chain.state == CHAIN_REST_STATE)
            half->digit[CHAIN_REST_STATE] = digit;
        rt->signal_valid = false;
    }
}

/* The lines that were written CHAIN_LINE_T before this moment reach the chain. */
static void chain_lines_change(realtime_model *rt, uint64_t at)
{
    divider_chain *c = &rt->chain;
    uint8_t before = c->lines;

    for (unsigned bit = 0; bit < CHAIN_LINES; bit++)
        if (((c->written ^ c->lines) >> bit & 1u) && c->changed_at[bit] + CHAIN_LINE_T == at)
            c->lines ^= (uint8_t)(1u << bit);
    for (unsigned h = 0; h < 2; h++)
        if ((before & CHAIN_SHIFT(h)) && !(c->lines & CHAIN_SHIFT(h)))
            chain_shift_in(rt, &c->half[h], c->lines & CHAIN_DATA);
}

static void chain_run(realtime_model *rt, uint64_t now)
{
    divider_chain *c = &rt->chain;

    for (;;) {
        uint8_t pending = c->written ^ c->lines;
        uint64_t change = UINT64_MAX;

        for (unsigned bit = 0; pending >> bit; bit++)
            if ((pending >> bit & 1u) && c->changed_at[bit] + CHAIN_LINE_T < change)
                change = c->changed_at[bit] + CHAIN_LINE_T;
        if (change <= now && change <= c->clock_at) {
            chain_lines_change(rt, change);
        } else if (c->clock_at <= now) {
            chain_clock(rt);
            c->clock_at += CHAIN_CLOCK_T;
        } else {
            return;
        }
    }
}

static void chain_write(realtime_model *rt, uint8_t value, uint64_t now)
{
    divider_chain *c = &rt->chain;

    for (unsigned bit = 0; bit < CHAIN_LINES; bit++)
        if ((value ^ c->written) >> bit & 1u)
            c->changed_at[bit] = now;
    c->written = value & CHAIN_MASK;
}

/* The oscillator frequency the digits stand for, in 100 Hz steps; false if they are no frequency. */
static bool chain_frequency(const divider_chain *c, double *hz)
{
    const uint8_t *coarse = c->half[COARSE].digit, *fine = c->half[FINE].digit;

    if (coarse[0] != 0 || coarse[6] != 1 || fine[2] != 0xB || fine[3] || fine[4] || fine[5] || fine[6] != 0xA)
        return false;
    if (fine[0] > 9 || fine[1] > 9 || coarse[5] > 10)
        return false;
    *hz = fine[0] * 100.0 + fine[1] * 1e3 + coarse[5] * 1e8;
    for (int i = 1; i <= 4; i++) {
        if (coarse[i] > 9)
            return false;
        *hz += coarse[i] * pow(10.0, 3 + i);
    }
    return true;
}

/* ---- RF and AF generator ------------------------------------------------------------------- */

#define SYNTH_OFFSET_HZ 400e6      /* mixed down by this for the two lowest bands */
#define OSCILLATOR_STOP 0.08       /* assumed: without a lock it runs this far beyond its range */
#define PAD_10DB_OUT 0x80u         /* E001 */
#define LEVEL_FULL_SCALE 249.0     /* the level DAC: volts follow (count + 20), which gives 0 to 0.7 dB */
#define LEVEL_OFFSET 20.0          /* less than the table in fw/level_table.h */

#define OUTPUT_MODE_MASK 0x0Fu
#define OUTPUT_AM 3u
#define OUTPUT_OFF 7u
#define ROUTING_LOW_RANGE 0x80u    /* fixed source: a quarter per count */
#define ROUTING_TRANSMIT 0x40u     /* the variable oscillator feeds AF GEN OUTPUT instead */
#define ROUTING_KIND 0x0Cu
#define ROUTING_PM 0x04u
#define AF_RANGE_MASK 0x0Fu
#define AF_RANGE_LOW 3u            /* variable oscillator: a quarter per count */
#define AF_RANGE_FINEST 7u         /* a tenth per count */
#define FM_KHZ_PER_COUNT 0.1
#define PM_RAD_PER_COUNT 0.1
#define AM_PERCENT_PER_COUNT (100.0 / 256.0)
#define FIXED_TONE_HZ 1000.0

#define AF_PLL_STROBE 0x04u        /* E017 */
#define AF_COUNT_MASK 0x03u        /* E017 */
#define AF_COUNT_TENTHS 0x03u      /* a count is 0.1 Hz, else 1 Hz */
#define AF_REFERENCE_HZ 10e6
#define AF_OSCILLATOR_HZ 6553600.0
#define AF_OSCILLATOR_STOP_HZ 8e6  /* assumed */

/* N / R from the latches of an MC145145; 0 when it was not programmed. */
static double pll_ratio(const uint8_t latch[8])
{
    unsigned n = latch[0] | latch[1] << 4 | latch[2] << 8 | (latch[3] & 3u) << 12;
    unsigned r = latch[4] | latch[5] << 4 | latch[6] << 8;

    return n && r ? (double)n / r : 0.0;
}

/* Bits 6-4 of a word are the latch's address, the low nibble its contents. */
static void pll_write(uint8_t latch[8], uint8_t word)
{
    latch[word >> 4 & 7u] = word & 0x0Fu;
}

static double af_oscillator_hz(const machine *m)
{
    double ratio = pll_ratio(m->rt.af_pll);

    return ratio > 0.0 ? AF_REFERENCE_HZ * ratio : AF_OSCILLATOR_STOP_HZ;
}

static double af_generator_hz(const machine *m)
{
    unsigned count = reg(m, REG_AF_COUNT_LOW) | (unsigned)reg(m, REG_AF_COUNT_HIGH) << 8;
    double step = (reg(m, REG_ATTEN) & AF_COUNT_MASK) == AF_COUNT_TENTHS ? 0.1 : 1.0;

    return count * step * af_oscillator_hz(m) / AF_OSCILLATOR_HZ;
}

/* After a change the generator drifts into place: still about +80 Hz after 2 s at the instrument. */
#define DRIFT_HZ 1500.0
#define DRIFT_T TICKS(700000)

/* The frequency at the output. Not locked, the oscillator stands at one of its stops. */
static double generator_hz(const machine *m, bool *locked)
{
    /* What the output makes of the oscillator in each band, by the value of E000. */
    static const struct {
        uint8_t band, divider;
        bool mixed;
    } outputs[] = {
        {0x8C, 2, true}, {0x4C, 2, true}, {0x84, 4, false}, {0x44, 4, false}, {0x80, 2, false},
        {0x40, 2, false}, {0x00, 2, false}, {0x70, 1, false}, {0x60, 1, false}, {0x20, 1, false},
    };
    uint8_t band = reg(m, REG_SYNTH_BAND);
    double low = 800e6, high = 1060e6, hz;

    *locked = false;
    if ((band & 0xC0u) == 0x80u) {
        low = 330e6;
        high = 520e6;
    } else if ((band & 0xC0u) == 0x40u) {
        low = 520e6;
        high = 800e6;
    }
    if (!chain_frequency(&m->rt.chain, &hz) || hz > high)
        hz = high * (1.0 + OSCILLATOR_STOP);
    else if (hz < low)
        hz = low * (1.0 - OSCILLATOR_STOP);
    else
        *locked = true;
    for (size_t i = 0; i < sizeof outputs / sizeof outputs[0]; i++)
        if (outputs[i].band == band)
            return (hz - (outputs[i].mixed ? SYNTH_OFFSET_HZ : 0.0)) / outputs[i].divider;
    *locked = false;
    return 0.0;
}

/* The level at the BNC socket. The full scale of the DAC without any pad is 0 dBm. */
static double generator_dbm(const machine *m)
{
    uint8_t atten = reg(m, REG_ATTEN);
    double count = reg(m, REG_LEVEL_DAC) + (reg(m, REG_OUTPUT_MODE) >> 6) / 4.0;
    double db = 20.0 * log10((count + LEVEL_OFFSET) / LEVEL_FULL_SCALE);

    db -= (atten & 0x80u ? 40.0 : 0.0) + (atten & 0x40u ? 40.0 : 0.0) + (atten & 0x20u ? 20.0 : 0.0);
    return db - (reg(m, REG_SYNTH_DATA) & PAD_10DB_OUT ? 0.0 : 10.0);
}

/* With two sources on, the stronger one counts. */
static void generator_modulation(const machine *m, rf_signal *s)
{
    uint8_t mode = reg(m, REG_OUTPUT_MODE) & OUTPUT_MODE_MASK, routing = reg(m, REG_ROUTING);
    uint8_t range = reg(m, REG_AF_SWITCHING) & AF_RANGE_MASK;
    double fixed = reg(m, REG_MOD_LEVEL) * (routing & ROUTING_LOW_RANGE ? 0.25 : 1.0);
    double variable = reg(m, REG_AF_LEVEL) * (range == AF_RANGE_LOW ? 0.25 : (range == AF_RANGE_FINEST ? 0.1 : 1.0));

    s->fm_khz = s->am_percent = s->tone_hz = 0.0;
    if (routing & ROUTING_TRANSMIT)
        variable = 0.0;
    if (mode == OUTPUT_OFF || (fixed <= 0.0 && variable <= 0.0))
        return;
    s->tone_hz = fixed >= variable ? FIXED_TONE_HZ : af_generator_hz(m);
    double counts = fmax(fixed, variable);
    if (mode == OUTPUT_AM)
        s->am_percent = counts * AM_PERCENT_PER_COUNT;
    else if ((routing & ROUTING_KIND) == ROUTING_PM)
        s->fm_khz = counts * PM_RAD_PER_COUNT * s->tone_hz / 1000.0;
    else
        s->fm_khz = counts * FM_KHZ_PER_COUNT;
}

/* ---- what is measured, and the measuring receiver ------------------------------------------ */

/*
 * E017 bit 3 clear puts the splitter for one-port duplex in, which joins the N socket, the generator
 * and the measuring side with a loss of 6 dB; the BNC socket is then disconnected. The self test
 * measures the generator that way. Power meter, RF counter and receiver share the 20 dB pad of
 * E006 bit 3.
 *
 * The receiver samples the signal with a harmonic of its oscillator, 110 kHz beside it. Off that IF
 * the discriminator gives noise, and the power meter, which sits behind the IF, only its zero point.
 * With too little signal the instrument measured is silent instead (noise 0), and its counter gives a
 * number that is wrong but may be steady, such as twice the frequency.
 * Assumed: the width of the IF, the levels counter and receiver need, and the level of the loop,
 * which is the one that gives the self test its 79 mW.
 */
#define SPLITTER_FACTOR 4.0
#define COUNTER_PAD_FACTOR 100.0
#define COUNTER_NEEDS_MW 0.045     /* at the detector: about 5 mW at the N socket */
#define COUNTER_SILENT_MW 0.0001   /* no false edges either */
#define RECEIVER_NEEDS_MW 0.0005
#define LOOP_MW 1.25               /* for a generator at 0 dBm */
#define PLAIN_SIGNAL_MW 1.0        /* of the command that only gives a frequency to count */

#define RECEIVER_STROBE 0x01u      /* E006 */
#define RECEIVER_LOW_BAND 0x02u
#define COUNTER_BUS_OFF 0x10u      /* the counter releases the data lines of E004 and E005 */
#define RECEIVER_REFERENCE_HZ 625e3
#define RECEIVER_MIX_LOW_HZ 1.3e6  /* range of its oscillator */
#define RECEIVER_MIX_HIGH_HZ 4.0e6
#define RECEIVER_OFFSET_HZ 10e6    /* added except in the low band */
#define RECEIVER_IF_HZ 110e3
#define RECEIVER_IF_WIDTH_HZ 20e3

/*
 * The loop of its oscillator compares at 265 Hz and is slow. On one instrument, with changes of the oscillator by 9 kHz
 * to 2.3 MHz, the IF was away for 0.6 s per MHz. Then the oscillator swung about its new frequency for another 0.2 to
 * 0.7 s: the IF and with it the power came and went, and the demodulator gave bursts of up to 12 kHz. The change may be
 * large from one channel to the next, where the harmonic changes.
 * Assumed: the shape of the swing, and what passes the filters of the IF.
 */
#define RECEIVER_SLEW_T (0.6e-6 * MACHINE_CPU_HZ) /* T-states per Hz */
#define RECEIVER_SWING_HZ 40e3
#define PI 3.14159265358979
#define RECEIVER_SWING_PERIOD_T TICKS(400000)
#define RECEIVER_SWING_T TICKS(150000)
#define RECEIVER_STILL_HZ 20.0
#define RECEIVER_STEP_T TICKS(1000)
#define RECEIVER_PASS_LOW_HZ 100e3
#define RECEIVER_PASS_HIGH_HZ 500e3
#define RECEIVER_BURST_KHZ 12.0
#define RECEIVER_SILENT 0.01                      /* with less of the signal at the IF than this there are no bursts */

static bool one_port(const machine *m)
{
    return !(reg(m, REG_ATTEN) & ATTEN_POWER_RANGE);
}

static const rf_signal *measured_signal(machine *m)
{
    realtime_model *rt = &m->rt;
    rf_signal *s = &rt->signal;
    bool n_measures = one_port(m) || (reg(m, REG_ATTEN) & ATTEN_N_MEASURES);

    if (rt->signal_valid)
        return s;
    rt->signal_valid = true;
    rt->signal_from_generator = false;
    *s = (rf_signal){0};
    if (!m->rf_model) {
        s->hz = m->rf_present ? (double)m->rf_hz : 0.0;
        s->mw = m->rf_present ? PLAIN_SIGNAL_MW : 0.0;
    } else if (m->rf_hz && m->rf_input_bnc != n_measures && !machine_bnc_tripped(m)) {
        s->hz = (double)m->rf_hz;
        s->mw = m->rf_input_bnc ? m->rf_input_mw : m->rf_input_mw / N_PAD_FACTOR;
        s->fm_khz = m->rf_fm_khz;
        s->tone_hz = m->rf_tone_hz;
    }
    if (one_port(m)) {
        double mw = LOOP_MW * pow(10.0, generator_dbm(m) / 10.0);

        if (mw > s->mw) {
            bool locked;

            s->mw = mw;
            s->hz = generator_hz(m, &locked);
            rt->signal_from_generator = true;
            if (s->hz != rt->generator_set_hz) {
                rt->generator_set_hz = s->hz;
                rt->generator_set_at = m->cpu.cycles;
            }
            generator_modulation(m, s);
        }
    }
    return s;
}

/* The level in front of RF counter and receiver. */
static double counter_mw(machine *m)
{
    double mw = measured_signal(m)->mw;

    if (one_port(m))
        mw /= SPLITTER_FACTOR;
    return reg(m, REG_RF_CONTROL) & RF_CONTROL_POWER_RANGE ? mw : mw / COUNTER_PAD_FACTOR;
}

/* The frequency its loop goes to; 0 when it was not programmed. */
static double receiver_mix_hz(const machine *m)
{
    double mix = RECEIVER_REFERENCE_HZ * pll_ratio(m->rt.receiver_pll);

    return mix > 0.0 ? fmin(fmax(mix, RECEIVER_MIX_LOW_HZ), RECEIVER_MIX_HIGH_HZ) : 0.0;
}

static double receiver_hz(const machine *m)
{
    double mix = receiver_mix_hz(m);

    if (mix <= 0.0)
        return 0.0;
    mix += m->rt.receiver_error_hz;
    return reg(m, REG_RF_CONTROL) & RECEIVER_LOW_BAND ? mix : RECEIVER_OFFSET_HZ + mix;
}

static void receiver_moves(realtime_model *rt, uint64_t at)
{
    double step = rt->receiver_step_hz, since = (double)(at - rt->receiver_changed_at), slew = fabs(step) * RECEIVER_SLEW_T;

    if (since < slew) {
        rt->receiver_error_hz = step * (1.0 - since / slew);
        return;
    }
    double swing = copysign(fmin(fabs(step), RECEIVER_SWING_HZ), -step) * exp(-(since - slew) / RECEIVER_SWING_T);

    rt->receiver_moves = fabs(swing) > RECEIVER_STILL_HZ;
    rt->receiver_error_hz = rt->receiver_moves ? swing * sin(2.0 * PI * (since - slew) / RECEIVER_SWING_PERIOD_T) : 0.0;
}

/* The IF from the nearest harmonic; without a signal or an oscillator there is none. */
static double receiver_if_hz(machine *m)
{
    double oscillator = receiver_hz(m), hz = measured_signal(m)->hz;

    if (oscillator <= 0.0 || hz <= 0.0)
        return 0.0;
    return fabs(fmax(1.0, floor(hz / oscillator + 0.5)) * oscillator - hz);
}

/* The part of the signal that is at the IF. */
static double receiver_passes(machine *m)
{
    double hz = receiver_if_hz(m);

    if (counter_mw(m) < RECEIVER_NEEDS_MW)
        return 0.0;
    if (!m->rt.receiver_moves)
        return fabs(hz - RECEIVER_IF_HZ) < RECEIVER_IF_WIDTH_HZ ? 1.0 : 0.0;
    return hz < RECEIVER_PASS_LOW_HZ ? pow(hz / RECEIVER_PASS_LOW_HZ, 3.0)
                                     : (hz > RECEIVER_PASS_HIGH_HZ ? pow(RECEIVER_PASS_HIGH_HZ / hz, 3.0) : 1.0);
}

static bool receiver_tuned(machine *m)
{
    return !m->rt.receiver_moves && receiver_passes(m) > 0.0;
}

/* E005 carries a word for the receiver's PLL only while the RF counter does not drive those lines. */
static void receiver_word(machine *m)
{
    realtime_model *rt = &m->rt;
    uint8_t control = reg(m, REG_RF_CONTROL);
    double before = receiver_mix_hz(m), after;

    if (!(control & RECEIVER_STROBE) || !(control & COUNTER_BUS_OFF))
        return;
    pll_write(rt->receiver_pll, reg(m, REG_RF_SELECT));
    after = receiver_mix_hz(m);
    if (after == before)
        return;
    rt->receiver_step_hz = (before > 0.0 ? before + rt->receiver_error_hz : RECEIVER_MIX_LOW_HZ) - after;
    rt->receiver_error_hz = rt->receiver_step_hz;
    rt->receiver_changed_at = m->cpu.cycles;
    rt->receiver_moves = true;
}

/* ---- demodulator, voltmeter and ADC --------------------------------------------------------- */

#define ADC_CONVERSION_T TICKS(290)   /* 64 + 8 clocks of 250 kHz */
#define ADC_PEAK_INPUTS 2u            /* inputs 0 and 1: peaks of the voltmeter line */
#define ADC_RMS_INPUT 2u
#define SETTLING_T TICKS(65000)       /* EE00 bit 2 after any access to the measurement switching */
#define SETTLING_FIRST 0xE030u
#define SETTLING_LAST 0xE03Fu

#define DEMODULATOR_MASK 0x03u        /* E03B */
#define DEMODULATOR_AM 0x00u
#define DEMODULATOR_FM 0x02u
#define VOLTS_PER_KHZ 5.0
#define VOLTS_PER_RAD 10.0
#define VOLTS_PER_PERCENT 1.0
#define DEMODULATED_REST 0.01         /* noise and distortion of the receiver: 40 dB SINAD */
#define NOISE_T TICKS(5000)           /* the noise changes this often */
#define NOISE_PEAK_LOW 0.6            /* single peaks, as a part of the highest ones */
#define NOISE_CREST 3.0               /* highest peaks to RMS */
#define NOISE_HZ_LOW 1000.0           /* zero crossings of the noise; assumed */
#define NOISE_HZ_HIGH 5000.0

/* Switches that a 0 closes */
#define RANGE_AF_OFF 0x10u            /* E03E: AF INPUT to the filters and the voltmeter */
#define RANGE_DEMODULATED_OFF 0x20u   /* E03E: the demodulated signal to them */
#define RANGE_PEAKS_OFF 0x01u         /* E03E: the voltmeter line to the peak detectors */
#define PATH_AF_OFF 0x80u             /* E03D: AF INPUT to scope and counter 3 */
#define PATH_FILTERED_OFF 0x40u       /* E03D: the signal behind the filters to them */

#define TRIGGER_GAIN 0x4Au            /* E03E: gain in front of counter 3; bit 1 is the voltmeter's range too */

#define PATH_POWER 0x02u              /* E03D: what the voltmeter line carries */
#define PATH_NOTCH 0x01u

/*
 * The converter (AD536 with 0.47 uF) averages the square of its input with this time constant. That
 * is why a reading needs the 65 ms of EE00 bit 2, and a drop by much more than 40 dB, as in an S/N
 * measurement, several times that. The amplifier in front of it limits beyond the ADC's range.
 */
#define RMS_T TICKS(5900)
#define RMS_LIMIT_COUNTS 600.0

/*
 * The peak detectors charge their 22 uF within milliseconds (assumed: 5 ms) and discharge through
 * 100 kohm and 68 kohm. After a drop, as behind a change of the range, a reading is too high for about
 * a second. A diode limits them a little above the ADC's range.
 */
#define PEAK_ATTACK_T TICKS(5000)
#define PEAK_DECAY_T TICKS(890000)
#define PEAK_LIMIT_COUNTS 270.0

/*
 * After a change between AF INPUT and the demodulator there is a rest of the signal before. On one instrument, with 0.5 V
 * of 1 kHz at AF INPUT, peak detectors that were on from the start showed 0.9 kHz of deviation where there was none. If
 * they came on after 2 ms it was 0.3 kHz, and nothing after 10 ms; with 100 and 300 Hz at first 1.9 kHz, and nothing
 * after 20 ms. Assumed: the shape, and that it depends on how far the signal before filled its range.
 */
#define SOURCE_REST_T TICKS(3000)
#define SOURCE_REST_VOLTS_PER_COUNT 0.04
#define SOURCE_REST_GONE_VOLTS 0.01

/* Bits that change what an ADC input gets, so that a conversion must not run meanwhile. */
#define FILTER_SWITCHES 0xCFu         /* E03B without the bit of the warning tone */
#define PATH_SWITCHES 0x0Fu           /* E03D without the scope */
#define RANGE_SWITCHES 0xB3u          /* E03E without the scope's gain and the coupling */

/* Counter 3 counts a clock over one period of the audio signal, or over ten. Timers measure every period and
 * latches take their decision at the next edge; RC filters give the choice a hysteresis (AB4 § 145-146, which
 * says about 1.2 kHz and 800 Hz). On the instrument 880 Hz and below are always single periods, 930 Hz and
 * above ten, also right after a pause; around 900 Hz both, and 885 Hz both after a higher tone. */
#define PERIOD_TENS_FROM_HZ 910.0
#define PERIOD_TENS_UNTIL_HZ 895.0
#define PERIOD_TENS_MAYBE_HZ 880.0 /* down to here either: 885 Hz stayed on ten after 2400 Hz, not after 2600 Hz */
#define PERIOD_FAST_FROM_HZ 800.0
#define PERIOD_FAST_CLOCK 5e6
#define PERIOD_SLOW_CLOCK 5e5
#define PERIOD_COUNTS 65535.0

typedef struct {
    double volts, notch_volts; /* RMS, without and with the notch filter */
    double peak_volts;
    double hz;
} audio;

/* The receiver's output; noise while it is not tuned. */
static audio demodulated(machine *m)
{
    const rf_signal *s = measured_signal(m);
    double passes = receiver_passes(m);
    audio a = {0};

    if (passes < 1.0) {
        double highest = (passes > RECEIVER_SILENT ? RECEIVER_BURST_KHZ : m->rt.noise_khz) * VOLTS_PER_KHZ;

        a.volts = highest / NOISE_CREST;
        a.notch_volts = machine_notch_volts(0.0, 0.0, a.volts);
        a.peak_volts = highest * m->rt.noise_peak;
        a.hz = m->rt.noise_hz;
        return a;
    }
    switch (reg(m, REG_AF_FILTER) & DEMODULATOR_MASK) {
    case DEMODULATOR_AM:
        a.peak_volts = s->am_percent * VOLTS_PER_PERCENT;
        break;
    case DEMODULATOR_FM:
        a.peak_volts = s->fm_khz * VOLTS_PER_KHZ;
        break;
    default: /* PM */
        a.peak_volts = s->tone_hz > 0.0 ? s->fm_khz * 1000.0 / s->tone_hz * VOLTS_PER_RAD : 0.0;
        break;
    }
    a.volts = a.peak_volts / sqrt(2.0);
    a.hz = s->tone_hz;
    a.notch_volts = machine_notch_volts(a.volts, a.hz, a.volts * DEMODULATED_REST);
    return a;
}

static audio af_input(machine *m)
{
    audio a = {.volts = m->af_volts, .notch_volts = m->af_notch_volts, .hz = m->af_counter_model ? m->af_hz : 0.0};

    if (m->af_follows_generator) {
        rf_signal s;
        double rest = m->af_volts / pow(10.0, m->af_sinad_db / 20.0);

        generator_modulation(m, &s);
        a.volts = s.tone_hz > 0.0 ? m->af_volts : rest;
        a.hz = s.tone_hz > 0.0 ? s.tone_hz : m->rt.noise_hz;
        a.notch_volts = machine_notch_volts(s.tone_hz > 0.0 ? a.volts : 0.0, s.tone_hz, rest);
    }
    a.peak_volts = a.volts * sqrt(2.0);
    return a;
}

/* Behind the audio filters, which are not modelled. */
static audio filtered(machine *m)
{
    uint8_t switches = reg(m, REG_METER_RANGE);

    if (!(switches & RANGE_DEMODULATED_OFF))
        return demodulated(m);
    return switches & RANGE_AF_OFF ? (audio){0} : af_input(m);
}

/* What counter 3 gets. */
static audio counted_audio(machine *m)
{
    uint8_t path = reg(m, REG_METER_PATH);

    if (!(path & PATH_FILTERED_OFF))
        return filtered(m);
    return path & PATH_AF_OFF ? (audio){0} : af_input(m);
}

/* The voltmeter line in ADC counts. */
static void voltmeter_line(machine *m, double *rms, double *peak)
{
    uint8_t path = reg(m, REG_METER_PATH);
    double volts_per_count = machine_volts_per_count(m);

    *rms = *peak = 0.0;
    if (path & PATH_POWER) {
        *rms = *peak = receiver_passes(m) * machine_power_counts(m, measured_signal(m)->mw);
    } else if (volts_per_count > 0.0) {
        audio a = filtered(m);

        *rms = (path & PATH_NOTCH ? a.notch_volts : a.volts) / volts_per_count;
        *peak = ((path & PATH_NOTCH ? a.notch_volts * sqrt(2.0) : a.peak_volts) + m->rt.source_rest_volts) / volts_per_count;
    }
}

static void detectors_run(machine *m, uint64_t elapsed)
{
    realtime_model *rt = &m->rt;
    uint8_t source = reg(m, REG_METER_RANGE) & (RANGE_AF_OFF | RANGE_DEMODULATED_OFF);
    double volts_per_count = machine_volts_per_count(m), rms, peak;

    if (source != rt->source) {
        rt->source = source;
        rt->source_rest_volts = fmin(rt->source_counts, PEAK_LIMIT_COUNTS) * SOURCE_REST_VOLTS_PER_COUNT;
    }
    voltmeter_line(m, &rms, &peak);
    rt->source_counts = volts_per_count > 0.0 ? filtered(m).peak_volts / volts_per_count : 0.0;
    rt->source_rest_volts *= exp(-(double)elapsed / SOURCE_REST_T);
    if (rt->source_rest_volts < SOURCE_REST_GONE_VOLTS)
        rt->source_rest_volts = 0.0;
    rms = fmin(rms, RMS_LIMIT_COUNTS);
    rt->rms_square = rms * rms + (rt->rms_square - rms * rms) * exp(-(double)elapsed / RMS_T);

    peak = reg(m, REG_METER_RANGE) & RANGE_PEAKS_OFF ? 0.0 : fmin(peak, PEAK_LIMIT_COUNTS);
    if (peak > rt->peak)
        rt->peak = peak + (rt->peak - peak) * exp(-(double)elapsed / PEAK_ATTACK_T);
    else
        rt->peak = fmax(peak, rt->peak * exp(-(double)elapsed / PEAK_DECAY_T));
}

static bool period_tens(const period_counter *c, double hz)
{
    return hz > PERIOD_TENS_FROM_HZ
           || (c->tens && (hz >= PERIOD_TENS_UNTIL_HZ || (hz >= PERIOD_TENS_MAYBE_HZ && c->keep_tens)));
}

static uint8_t period_status(const period_counter *c, double hz)
{
    return period_tens(c, hz) ? STATUS_AF_CLOCK : (hz > PERIOD_FAST_FROM_HZ ? 0x08u : 0x00u);
}

/* Each edge copies the count to the hold register and starts again from 1. Without an edge the
 * counter runs to its end and then stands at COUNTER_NO_EDGES; the first edge after that copies it. The next
 * count is only a part of a period, or over ten periods of ten: a frequency far too high, as the instrument
 * shows after a pause. */
static void period_run(machine *m, uint64_t elapsed)
{
    period_counter *c = &m->rt.period;
    audio a = counted_audio(m);
    bool signal = a.volts >= AF_TRIGGER_MIN_VOLTS && a.hz > 0.0;

    if (signal && a.hz != c->last_hz)
        c->keep_tens = random_between(&m->rt, 0.0, 1.0) < 0.5;
    if (signal)
        c->tens = period_tens(c, a.hz);
    /* Seen on the instrument at 2400 Hz to 885 Hz: an edge of its own after the step splits one count in two,
     * 3363.2 and 1476.3 Hz (the mix), or after the mix 4441.7 and 1106.0 Hz (the next tone). */
    if (signal && c->last_hz > 0.0 && a.hz < c->last_hz / 2.0 && random_between(&m->rt, 0.0, 1.0) < 0.3) {
        c->glitch_at = m->cpu.cycles + TICKS(random_between(&m->rt, 1000.0, 12000.0));
        c->glitch_lost = random_between(&m->rt, 0.0, 1.0) < 0.3; /* the firmware misses it: 983.9 Hz for 885 Hz */
    }
    if (signal && c->last_hz > 0.0 && a.hz != c->last_hz && (c->force_missed || c->force_glitch_us > 0.0)) {
        c->phase -= (c->tens ? 0.1 : 1.0) * c->force_missed;
        if (c->force_glitch_us > 0.0) {
            c->glitch_at = m->cpu.cycles + TICKS(c->force_glitch_us);
            c->glitch_lost = c->force_glitch_lost;
        }
        c->force_missed = 0;
        c->force_glitch_us = 0.0;
    }
    /* Seen at 1124 Hz to 1197 Hz, once in about 120 steps: the trigger misses an edge or two, 920.8 Hz for a mix. */
    if (signal && c->last_hz > 0.0 && a.hz != c->last_hz && random_between(&m->rt, 0.0, 1.0) < 0.01)
        c->phase -= (c->tens ? 0.1 : 1.0) * (random_between(&m->rt, 0.0, 1.0) < 0.5 ? 1.0 : 2.0);
    c->last_hz = signal ? a.hz : 0.0;
    if (c->glitch_at && m->cpu.cycles >= c->glitch_at) {
        c->glitch_at = 0;
        if (signal && !c->overflowed) {
            if (!c->glitch_lost)
                c->hold = (uint16_t)(c->count + 1.0);
            c->count = 0.0;
        }
    }
    double clock = (a.hz > PERIOD_FAST_FROM_HZ || c->tens) && (signal || !c->slow) ? PERIOD_FAST_CLOCK
                                                                                : PERIOD_SLOW_CLOCK;
    double edges_per_second = c->tens ? a.hz / 10.0 : a.hz;
    double seconds = (double)elapsed / MACHINE_CPU_HZ;

    if (!signal)
        edges_per_second = 0.0;
    double phase = c->phase + edges_per_second * seconds, edges = floor(phase);

    if (edges > 0.0) {
        bool whole = edges > 1.0; /* the last period passed with the signal of now */
        double counts = whole ? clock / edges_per_second
                              : c->count + clock * (1.0 - c->phase) / edges_per_second;

        bool after_pause = !whole && (c->overflowed || c->slow);

        if (after_pause && c->slow) /* 47527 after 94 ms of a pause, read as 1052 Hz over ten periods */
            counts = c->count;

        if (c->settling > 0 && !c->tens) { /* 894.8, 891.9, 876.6, 887.9 Hz at 885 Hz on the instrument */
            counts *= 1.0 + random_between(&m->rt, -0.012, 0.012);
            c->settling--;
        }

        c->hold = (after_pause && c->overflowed) || counts >= PERIOD_COUNTS ? COUNTER_NO_EDGES
                                                                             : (uint16_t)(counts + 0.5);
        c->count = clock * (phase - edges) / edges_per_second;
        if (after_pause)
            c->settling = 4;
        if (after_pause) /* seen on the instrument: one part, or over ten periods a short one and then another */
            c->partials = c->tens && random_between(&m->rt, 0.0, 1.0) < 0.25 ? 2 : 1;
        if (c->partials > 0) { /* what the divider or the trigger had done before */
            double done = c->partials == 2 ? random_between(&m->rt, 0.8, 0.97) : random_between(&m->rt, 0.0, 1.0);

            phase = edges + fmin(phase - edges + done, 0.99);
            c->partials--;
        }
        c->overflowed = false;
        c->slow = false;
    } else {
        c->count += clock * seconds;
    }
    if (!signal && c->had_signal) /* the filters ring on: one more edge, mostly a period far too long, 3 to 9 ms
                                   * after the last on the instrument */
        c->tail_at = m->cpu.cycles + TICKS(random_between(&m->rt, 2000.0, 10000.0));
    c->had_signal = signal;
    if (!signal && c->tail_at && m->cpu.cycles >= c->tail_at) {
        c->tail_at = 0;
        if (c->count < PERIOD_COUNTS) {
            c->hold = (uint16_t)(c->count + 0.5);
            c->count = 0.0;
        }
        /* Seen on the instrument: after the edge the slow clock (41.4 Hz), so that the counter stands at
         * COUNTER_NO_EDGES only after 131 ms, and the first count of the next tone is the time since. */
        c->slow = random_between(&m->rt, 0.0, 1.0) < 0.4;
    }
    if (signal)
        c->tail_at = 0;
    c->overflowed |= c->count >= PERIOD_COUNTS;
    c->phase = phase - edges;
    if (!signal && c->overflowed && c->tens) /* the first edge after the pause comes with its first period */
        c->phase = 0.9;
}

/* A step of the trigger amplifier's gain makes an edge of its own. */
static void period_disturb(period_counter *c)
{
    c->hold = c->overflowed ? COUNTER_NO_EDGES : (uint16_t)(c->count + 1.0);
    c->count = 0.0;
    c->overflowed = false;
}

static void period_save(period_counter *c)
{
    c->hold = c->overflowed ? COUNTER_NO_EDGES : (uint16_t)(c->count + 1.0);
}

/* Everything that depends on the analog circuits, up to the present, with the switches as they are. */
static void analog_run(machine *m)
{
    realtime_model *rt = &m->rt;
    uint64_t elapsed = m->cpu.cycles - rt->analog_at;

    if (!elapsed)
        return;
    while ((rt->receiver_moves || rt->source_rest_volts > 0.0) && elapsed) {
        uint64_t step = elapsed < RECEIVER_STEP_T ? elapsed : RECEIVER_STEP_T;

        detectors_run(m, step);
        period_run(m, step);
        rt->analog_at += step;
        elapsed -= step;
        if (rt->receiver_moves)
            receiver_moves(rt, rt->analog_at);
    }
    rt->analog_at = m->cpu.cycles;
    if (elapsed) {
        detectors_run(m, elapsed);
        period_run(m, elapsed);
    }
    if (m->cpu.cycles >= rt->noise_until) {
        rt->noise_until = m->cpu.cycles + NOISE_T;
        rt->noise_peak = random_between(rt, NOISE_PEAK_LOW, 1.0);
        rt->noise_hz = random_between(rt, NOISE_HZ_LOW, NOISE_HZ_HIGH);
    }
}

static uint8_t adc_counts(double counts)
{
    return counts >= 255.0 ? 255 : (uint8_t)counts;
}

/* What the ADC makes of an input now. */
static uint8_t adc_input(machine *m, uint8_t input)
{
    analog_run(m);
    if (input < ADC_PEAK_INPUTS)
        return adc_counts(m->rt.peak + 0.5);
    if (input == ADC_RMS_INPUT) {
        /* Rounded as without the real-time model; the small share covers the settling. */
        double rounding = reg(m, REG_METER_PATH) & PATH_POWER ? 0.5 : 0.02;

        return adc_counts(sqrt(m->rt.rms_square) + rounding);
    }
    return m->adc[input];
}

/* The ADC0809 converts what its input had at the start. The result replaces the last one at the end;
 * another start before that aborts the conversion, and the last result stays. */
static void adc_start(machine *m, uint8_t input)
{
    realtime_model *rt = &m->rt;

    rt->counts.conversions++;
    if (rt->adc_busy)
        rt->counts.aborted++;
    rt->adc_busy = true;
    rt->adc_input = input;
    rt->adc_next = adc_input(m, input);
    rt->adc_done_at = m->cpu.cycles + ADC_CONVERSION_T;
}

static void adc_run(machine *m)
{
    if (m->rt.adc_busy && m->cpu.cycles >= m->rt.adc_done_at) {
        m->rt.adc_busy = false;
        m->adc_output = m->rt.adc_next;
    }
}

static void note_switching(machine *m, uint16_t a, uint8_t changed)
{
    bool switched = (a == REG_AF_FILTER && (changed & FILTER_SWITCHES))
                    || (a == REG_METER_PATH && (changed & PATH_SWITCHES))
                    || (a == REG_METER_RANGE && (changed & RANGE_SWITCHES))
                    || (a == REG_RF_CONTROL && (changed & RF_CONTROL_POWER_RANGE))
                    || (a == REG_ATTEN && (changed & ATTEN_POWER_RANGE));

    if (switched && m->rt.adc_busy && m->rt.adc_input <= ADC_RMS_INPUT)
        m->rt.counts.switched++;
}

/* ---- Am9513 and RF counter ------------------------------------------------------------------ */

/*
 * Counter 2 makes the gate of the RF counter, in the mode both firmwares use (0242, "G" in the data
 * book): started, it runs to its overflow (TC), reloads from HOLD, runs to the next overflow, reloads
 * from LOAD and stops. The output changes at the end of each overflow, which lasts one clock. The gate
 * is open between the two, for HOLD clocks of 100 us. Another start while it runs only resets which
 * register reloads next: in the first overflow, that makes HOLD run twice, and the counter stops with
 * the gate open. No other mode is modelled; the counter then stands still.
 */
#define GATE_MODE 0x0242u
#define TIMER_MASTER 0x8AC0u          /* the master mode both firmwares use: 10 kHz at the FOUT pin */
#define FOUT_T TICKS(100)

#define TIMER_POINTER_END 0x20u       /* commands below this set the data pointer */
#define TIMER_LOAD 0x40u
#define TIMER_LOAD_ARM 0x60u
#define TIMER_ARM 0x20u
#define TIMER_DISARM_SAVE 0x80u
#define TIMER_SAVE 0xA0u
#define TIMER_DISARM 0xC0u
#define TIMER_OTHER 0xE0u
#define TIMER_OUT2_HIGH 0xEAu
#define TIMER_OUT2_LOW 0xE2u
#define TIMER_RESET 0xFFu
#define TIMER_COUNTER2 0x02u          /* in the mask of a command */
#define TIMER_COUNTER3 0x04u
#define TIMER_CONTROL_GROUP 7u
#define TIMER_COUNTERS 5u
enum { ELEMENT_MODE, ELEMENT_LOAD, ELEMENT_HOLD, ELEMENT_HOLD_ONLY };

#define SELECT_CLEAR 0x0Fu            /* digit number that clears the RF counter */
#define RF_COUNT_LIMIT 1000000000ull

static void gate_overflow(gate_counter *c)
{
    c->in_tc = true;
    c->count = c->hold_next ? c->hold : c->load;
    c->stop_after_tc = !c->hold_next;
    c->hold_next = !c->hold_next;
}

static void gate_end_overflow(gate_counter *c)
{
    c->in_tc = false;
    c->out = !c->out;
    if (c->stop_after_tc)
        c->armed = c->stop_after_tc = false;
}

static void gate_clock(gate_counter *c)
{
    if (c->in_tc) { /* this edge counts even when the counter is stopped */
        c->count--;
        gate_end_overflow(c);
    } else if (c->armed && c->mode == GATE_MODE) {
        if (c->count == 1u)
            gate_overflow(c);
        else
            c->count--;
    }
}

static void gate_load(gate_counter *c)
{
    if (c->in_tc) {
        bool from_hold = c->armed && !c->stop_after_tc && c->hold_next;

        gate_end_overflow(c);
        c->count = from_hold ? c->hold : c->load;
    } else if (c->count == 1u) {
        gate_overflow(c); /* the load takes the counter into its overflow */
    } else {
        c->count = c->load;
    }
}

static void gate_command(realtime_model *rt, uint8_t command)
{
    gate_counter *c = &rt->gate;

    switch (command) {
    case TIMER_LOAD:
        gate_load(c);
        break;
    case TIMER_LOAD_ARM:
        gate_load(c);
        /* fall through */
    case TIMER_ARM:
        rt->counts.gate_starts++;
        if (c->armed)
            rt->counts.gate_restarts++;
        c->armed = c->hold_next = true;
        c->stop_after_tc = false;
        break;
    case TIMER_DISARM:
    case TIMER_DISARM_SAVE:
        if (c->in_tc)
            c->stop_after_tc = true;
        else
            c->armed = false;
        break;
    default:
        break;
    }
}

/* Counts per T-state while the gate is open; a prescaler of 4 works in the coarse range. */
static double rf_count_rate(machine *m, uint64_t at)
{
    double hz = measured_signal(m)->hz, mw = counter_mw(m);

    if (mw < COUNTER_SILENT_MW || reg(m, REG_RF_SELECT) >> 4 == SELECT_CLEAR)
        return 0.0;
    if (mw < COUNTER_NEEDS_MW)
        hz *= 2.0;
    if (m->rt.signal_from_generator && at > m->rt.generator_set_at)
        hz += DRIFT_HZ * exp(-(double)(at - m->rt.generator_set_at) / DRIFT_T);
    return hz / MACHINE_CPU_HZ * (reg(m, REG_RF_CONTROL) & RF_CONTROL_FINE ? 1.0 : 0.25);
}

/* FOUT falls at every multiple of its period; that edge reaches the counter while EE00 bit 0 is set. */
static void gate_run(machine *m)
{
    gate_counter *c = &m->rt.gate;
    uint64_t now = m->cpu.cycles;

    while (c->at < now) {
        uint64_t edge = (c->at / FOUT_T + 1u) * FOUT_T, to = edge < now ? edge : now;

        if (!c->out)
            m->rt.rf_count += rf_count_rate(m, c->at) * (double)(to - c->at);
        c->at = to;
        if (to == edge && c->clock_enabled && m->rt.timer_master == TIMER_MASTER)
            gate_clock(c);
    }
}

static void gate_enable(machine *m, bool enable)
{
    gate_counter *c = &m->rt.gate;
    bool fout_high = m->cpu.cycles % FOUT_T >= FOUT_T / 2u;

    /* Both go through a NAND gate, so switching off while FOUT is high makes an edge too. */
    if (c->clock_enabled && !enable && fout_high && m->rt.timer_master == TIMER_MASTER)
        gate_clock(c);
    c->clock_enabled = enable;
}

static uint8_t rf_digit(const machine *m)
{
    unsigned digit = reg(m, REG_RF_SELECT) >> 4;
    uint64_t count = (uint64_t)(m->rt.rf_count + 0.5) % RF_COUNT_LIMIT;

    if (reg(m, REG_RF_CONTROL) & COUNTER_BUS_OFF)
        return reg(m, REG_RF_SELECT) & 0x0Fu; /* these lines carry the latch of E005 instead */
    if (digit >= RF_DIGITS)
        return 0;
    while (digit--)
        count /= 10;
    return (uint8_t)(count % 10);
}

static void timer_point(realtime_model *rt, uint8_t group, uint8_t element)
{
    rt->timer_group = group;
    rt->timer_element = element;
    rt->timer_high_byte = false;
}

/* The data pointer moves on by itself after both bytes of a register. */
static void timer_next(realtime_model *rt)
{
    uint8_t group = rt->timer_group, element = rt->timer_element;

    if (group == TIMER_CONTROL_GROUP)
        timer_point(rt, group, (uint8_t)((element + 1u) % 3u));
    else if (element >= ELEMENT_HOLD)
        timer_point(rt, (uint8_t)(group % TIMER_COUNTERS + 1u), element == ELEMENT_HOLD ? ELEMENT_MODE : element);
    else
        timer_point(rt, group, (uint8_t)(element + 1u));
}

static void timer_write(machine *m, uint8_t v)
{
    realtime_model *rt = &m->rt;

    if (!rt->timer_high_byte) {
        rt->timer_low = v;
        rt->timer_high_byte = true;
        return;
    }
    uint16_t value = (uint16_t)(rt->timer_low | v << 8);
    if (rt->timer_group == 2u) {
        if (rt->timer_element == ELEMENT_MODE)
            rt->gate.mode = value;
        else if (rt->timer_element == ELEMENT_LOAD)
            rt->gate.load = value;
        else
            rt->gate.hold = value;
    } else if (rt->timer_group == TIMER_CONTROL_GROUP && rt->timer_element == ELEMENT_HOLD) {
        rt->timer_master = value;
    }
    timer_next(rt);
}

/* The chip fetches a register when the data pointer reaches it. Only counter 3 is worth reading. */
static void timer_fetch(machine *m)
{
    analog_run(m);
    m->timer_hold[3] = m->rt.period.hold;
}

static uint8_t timer_read(machine *m)
{
    realtime_model *rt = &m->rt;
    uint16_t value = rt->timer_group <= TIMER_COUNTERS ? m->timer_hold[rt->timer_group] : 0;

    if (rt->timer_group == 2u)
        value = rt->gate.hold;
    if (!rt->timer_high_byte) {
        rt->timer_high_byte = true;
        return (uint8_t)value;
    }
    timer_next(rt);
    return (uint8_t)(value >> 8);
}

static void timer_command(machine *m, uint8_t v)
{
    realtime_model *rt = &m->rt;

    if (v < TIMER_POINTER_END) {
        uint8_t group = v & 7u;

        if (group == 0 || group == 6u)
            return;
        timer_point(rt, group, v >> 3 & 3u);
        if (group == 3u)
            timer_fetch(m);
        return;
    }
    if (v == TIMER_RESET) {
        rt->gate = (gate_counter){.mode = 0x0B00, .out = rt->gate.out, .clock_enabled = rt->gate.clock_enabled, .at = rt->gate.at};
        rt->timer_master = 0;
        return;
    }
    if (v >= TIMER_OTHER) {
        if (v == TIMER_OUT2_HIGH || v == TIMER_OUT2_LOW)
            rt->gate.out = v == TIMER_OUT2_HIGH;
        return;
    }
    uint8_t command = v & 0xE0u;
    if ((command == TIMER_SAVE || command == TIMER_DISARM_SAVE) && (v & TIMER_COUNTER3)) {
        analog_run(m);
        period_save(&rt->period);
    }
    if (v & TIMER_COUNTER2)
        gate_command(rt, command);
}

/* ---- keyboard ------------------------------------------------------------------------------- */

#define BOUNCE_MIN_T TICKS(200)   /* how long a bouncing contact stays open or closed, at random */
#define BOUNCE_MAX_T TICKS(5000)
#define KEY_STEP_T TICKS(100)      /* the key lines are looked at this often */

/* The key line reaches the clock of the latch through 470 ohm and 4.7 uF (AB4), and the clock switches at about
 * 1.3 V of the line's 3.4 V. So the latch takes a key 1 ms after its contact closed, and gets another edge only once
 * the contact has been open for 2 ms. Worked out from the parts; on an instrument the first scan came 1.2 ms after
 * the contact, the median of 17 presses. */
#define KEY_RC_T TICKS(2200)
#define KEY_THRESHOLD 0.38

/* A bouncing contact, some time after it started with one state. The answer for a moment is always the
 * same, whenever one looks. */
static bool contact_bounces(bool closed, uint64_t from, uint64_t since)
{
    uint64_t random = from;

    for (uint64_t end = 0;; closed = !closed) {
        random = random * 6364136223846793005ull + 1442695040888963407ull;
        end += BOUNCE_MIN_T + (random >> 33) % (BOUNCE_MAX_T - BOUNCE_MIN_T);
        if (since < end)
            return closed;
    }
}

static bool contact_closed(const realtime_model *rt, const key_contact *k, uint64_t now)
{
    if (k->release == 0 || now < k->press || now >= k->release + rt->bounce)
        return false;
    if (now >= k->release)
        return contact_bounces(false, k->release, now - k->release);
    return now - k->press >= rt->bounce || contact_bounces(true, k->press, now - k->press);
}

static uint8_t key_rows_for(const machine *m, uint64_t now, uint8_t columns)
{
    uint8_t rows = 0xFF;

    for (int i = 0; i < KEY_CONTACTS; i++) {
        const key_contact *k = &m->rt.keys[i];

        if (contact_closed(&m->rt, k, now) && !(columns >> k->col & 1u))
            rows &= (uint8_t)~(1u << k->row);
    }
    return rows;
}

static uint8_t key_rows(const machine *m, uint64_t now)
{
    return key_rows_for(m, now, m->columns);
}

/* The latch behind RST 6.5 takes the moment the capacitor passes the threshold, and is held clear by EE00
 * bit 5. A scan that drives the columns one by one is too short to set it again while a key is held. */
static void key_lines(machine *m, uint64_t now)
{
    realtime_model *rt = &m->rt;
    double end = rt->key_line ? 1.0 : 0.0;
    double charge = end + (rt->key_charge - end) * exp(-(double)(now - rt->key_charge_at) / KEY_RC_T);

    if (charge > KEY_THRESHOLD && rt->key_charge <= KEY_THRESHOLD && (reg(m, REG_CONTROL) & KEY_IRQ_CLEAR_BIT))
        m->key_irq = true;
    rt->key_charge = charge;
    rt->key_charge_at = now;
    rt->key_line = key_rows(m, now) != 0xFF;
}

void rt_run_keys(machine *m)
{
    realtime_model *rt = &m->rt;
    uint64_t now = m->cpu.cycles;
    bool active = rt->key_line;

    for (int i = 0; i < KEY_CONTACTS; i++)
        active |= rt->keys[i].release && rt->keys_at < rt->keys[i].release + rt->bounce;
    if (active)
        for (uint64_t at = rt->keys_at + KEY_STEP_T; at < now; at += KEY_STEP_T)
            key_lines(m, at);
    if (active)
        key_lines(m, now);
    rt->keys_at = now;
}

void rt_press_key(machine *m, int row, int col, uint64_t hold)
{
    realtime_model *rt = &m->rt;
    key_contact *free_contact = &rt->keys[0];

    rt_run_keys(m);
    for (int i = 1; i < KEY_CONTACTS; i++)
        if (rt->keys[i].release < free_contact->release)
            free_contact = &rt->keys[i]; /* the one released first */
    *free_contact = (key_contact){.row = row, .col = col, .press = m->cpu.cycles, .release = m->cpu.cycles + hold};
    key_lines(m, m->cpu.cycles);
}

/* ---- the registers --------------------------------------------------------------------------- */

void rt_run(machine *m)
{
    adc_run(m);
    chain_run(&m->rt, m->cpu.cycles);
    gate_run(m);
    rt_run_keys(m);
}

static bool switches_analog(uint16_t a)
{
    return a <= REG_LEVEL_DAC || (a >= SETTLING_FIRST && a <= SETTLING_LAST);
}

void rt_before_write(machine *m, uint16_t a)
{
    rt_run(m);
    if (switches_analog(a))
        analog_run(m);
}

void rt_before_input(machine *m)
{
    if (!m->rt.on)
        return;
    rt_run(m);
    analog_run(m);
}

void rt_after_input(machine *m)
{
    m->rt.signal_valid = false;
}

bool rt_write(machine *m, uint16_t a, uint8_t before)
{
    realtime_model *rt = &m->rt;
    uint8_t v = reg(m, a);

    if (a >= SETTLING_FIRST && a <= SETTLING_LAST)
        rt->settled_at = m->cpu.cycles + SETTLING_T;
    if (switches_analog(a)) {
        rt->signal_valid = false;
        note_switching(m, a, before ^ v);
    }
    if (a == REG_METER_RANGE && ((before ^ v) & TRIGGER_GAIN) && counted_audio(m).volts >= AF_TRIGGER_MIN_VOLTS)
        period_disturb(&rt->period);
    if (a >= REG_ADC && a < REG_ADC + ADC_INPUTS) {
        adc_start(m, (uint8_t)(a - REG_ADC));
        return true;
    }
    switch (a) {
    case REG_SYNTH_DATA:
        chain_write(rt, v, m->cpu.cycles);
        return true;
    case REG_RF_SELECT:
        if (v >> 4 == SELECT_CLEAR && !(reg(m, REG_RF_CONTROL) & COUNTER_BUS_OFF))
            rt->rf_count = 0.0;
        receiver_word(m);
        return true;
    case REG_RF_CONTROL:
        receiver_word(m);
        return true;
    case REG_AF_COUNT_LOW:
    case REG_ATTEN:
        if (reg(m, REG_ATTEN) & AF_PLL_STROBE)
            pll_write(rt->af_pll, reg(m, REG_AF_COUNT_LOW));
        return true;
    case REG_COLS:
        if (v != m->columns) {
            rt->columns_before = m->columns;
            rt->columns_changed_at = m->cpu.cycles;
        }
        m->columns = v;
        key_lines(m, m->cpu.cycles);
        return true;
    case REG_TIMER_DATA:
        timer_write(m, v);
        return true;
    case REG_TIMER_CONTROL:
        timer_command(m, v);
        return true;
    case REG_CONTROL:
        gate_enable(m, v & 1u);
        if (!(v & KEY_IRQ_CLEAR_BIT))
            m->key_irq = false;
        return true;
    default:
        return false;
    }
}

static uint8_t read_status(machine *m)
{
    uint8_t value = (uint8_t)((m->status_in & 0x7B) | machine_sync_bit(m));
    audio a = counted_audio(m);

    if (m->af_counter_model || a.hz > 0.0)
        value = (uint8_t)((value & ~STATUS_AF_CLOCK) | (a.volts < AF_TRIGGER_MIN_VOLTS ? 0 : period_status(&m->rt.period, a.hz)));
    if (m->cpu.cycles >= m->rt.settled_at)
        value |= STATUS_SETTLED;
    if (m->overheat || machine_bnc_tripped(m))
        value |= STATUS_OVERLOAD;
    return value;
}

bool rt_read(machine *m, uint16_t a, uint8_t *value)
{
    realtime_model *rt = &m->rt;

    rt_run(m);
    if (a >= SETTLING_FIRST && a <= SETTLING_LAST)
        rt->settled_at = m->cpu.cycles + SETTLING_T;
    if (a >= REG_ADC && a < REG_ADC + ADC_INPUTS) {
        if (rt->adc_busy)
            rt->counts.read_unfinished++;
        *value = m->adc_output;
        return true;
    }
    switch (a) {
    case REG_ROWS:
        *value = key_rows(m, m->cpu.cycles);
        /* A row that a key pulls down through some resistance falls slowly: for a while after a change of
         * the columns it still reads high where the columns before let it go. */
        if (rt->row_fall && m->cpu.cycles - rt->columns_changed_at < rt->row_fall)
            *value |= key_rows_for(m, m->cpu.cycles, rt->columns_before);
        /* A worn contact near the switching level: while the scan raises a single column, some looks in
         * eight, at random, see it open, as if that column had released the row. */
        if (rt->worn_eighths && *value != 0xFF && m->columns && !(m->columns & (m->columns - 1u))
            && ((++rt->worn_reads * 2654435761u) >> 29) < rt->worn_eighths)
            *value = 0xFF;
        return true;
    case REG_CONTROL:
        *value = read_status(m);
        return true;
    case REG_RF_DATA:
        *value = rf_digit(m);
        return true;
    case REG_TIMER_DATA:
        *value = timer_read(m);
        return true;
    case REG_TIMER_CONTROL:
        *value = rt->gate.out ? TIMER_OUT2 : 0; /* other status bits are not modelled */
        return true;
    default:
        return false;
    }
}

/* ---- for the users of the machine ------------------------------------------------------------ */

#define NOISE_DEFAULT_KHZ 18.0

void machine_set_realtime(machine *m, bool on, uint32_t seed)
{
    realtime_model *rt = &m->rt;
    uint64_t now = m->cpu.cycles;

    *rt = (realtime_model){.on = on, .random = seed * 2654435761u ^ 0x2955u, .noise_khz = NOISE_DEFAULT_KHZ};
    if (!rt->random)
        rt->random = 1;
    for (unsigned i = 0; i < RANDOM_WARM_UP; i++)
        random_bits(rt);
    rt->analog_at = rt->settled_at = rt->gate.at = rt->keys_at = rt->key_charge_at = now;
    rt->noise_peak = 1.0;
    rt->noise_hz = NOISE_HZ_LOW;
    rt->gate.out = random_below(rt, 2);
    rt->period.hold = COUNTER_NO_EDGES;
    rt->period.overflowed = true;
    chain_power_on(m);
}

void machine_af_counter_disturb(machine *m, int missed_edges, double extra_edge_us, bool part_lost)
{
    m->rt.period.force_missed = missed_edges;
    m->rt.period.force_glitch_us = extra_edge_us;
    m->rt.period.force_glitch_lost = part_lost;
}

void machine_set_rf_modulation(machine *m, double khz, double tone_hz)
{
    rt_before_input(m);
    m->rf_fm_khz = khz;
    m->rf_tone_hz = tone_hz;
    rt_after_input(m);
}

void machine_set_noise(machine *m, double khz)
{
    rt_before_input(m);
    m->rt.noise_khz = khz;
}

void machine_set_af_receiver(machine *m, double volts, double sinad_db)
{
    rt_before_input(m);
    m->af_model = m->af_counter_model = true;
    m->af_follows_generator = true;
    m->af_volts = volts;
    m->af_sinad_db = sinad_db;
}

void machine_set_key_worn(machine *m, uint8_t eighths)
{
    m->rt.worn_eighths = eighths;
    m->rt.worn_reads = 0;
}

void machine_set_key_row_fall(machine *m, double us)
{
    m->rt.row_fall = TICKS(us);
}

void machine_set_key_bounce(machine *m, double ms)
{
    rt_run_keys(m);
    m->rt.bounce = TICKS(ms * 1000.0);
}

void machine_set_gate(machine *m, gate_state state)
{
    gate_counter *c = &m->rt.gate;

    gate_run(m);
    c->armed = state != GATE_STOPPED_OPEN && state != GATE_STOPPED_CLOSED;
    c->in_tc = state == GATE_FIRST_TC || state == GATE_SECOND_TC;
    c->hold_next = state == GATE_DELAY || state == GATE_SECOND_TC;
    c->stop_after_tc = state == GATE_SECOND_TC;
    c->count = !c->armed ? 1u : (state == GATE_SECOND_TC ? c->load : 1234u);
    c->out = state == GATE_STOPPED_CLOSED || state == GATE_DELAY || state == GATE_FIRST_TC;
}

/* Whether the receiver is tuned to the signal once its oscillator stands still. */
static bool receiver_set(machine *m)
{
    realtime_model *rt = &m->rt;
    double error = rt->receiver_error_hz;
    bool moves = rt->receiver_moves, set;

    rt->receiver_error_hz = 0.0;
    rt->receiver_moves = false;
    set = receiver_tuned(m);
    rt->receiver_error_hz = error;
    rt->receiver_moves = moves;
    return set;
}

void machine_get_state(machine *m, machine_state *state)
{
    rf_signal generator;

    rt_run(m);
    if (m->rt.receiver_moves)
        analog_run(m);
    generator_modulation(m, &generator);
    const rf_signal *s = measured_signal(m);
    *state = (machine_state){
        .generator_dbm = generator_dbm(m),
        .generator_fm_khz = generator.fm_khz,
        .generator_am_percent = generator.am_percent,
        .generator_tone_hz = generator.tone_hz,
        .af_generator_locked = fabs(af_oscillator_hz(m) - AF_OSCILLATOR_HZ) < 1.0,
        .af_generator_hz = af_generator_hz(m),
        .receiver_hz = receiver_hz(m),
        .signal_hz = s->hz,
        .signal_mw = s->mw,
        .if_hz = receiver_if_hz(m),
        .receiver_tuned = receiver_tuned(m),
        .receiver_set = receiver_set(m),
        .pad_in = !(reg(m, REG_RF_CONTROL) & RF_CONTROL_POWER_RANGE),
        .gate_open = !m->rt.gate.out,
        .gate_running = m->rt.gate.armed,
        .counts = m->rt.counts,
    };
    state->generator_hz = generator_hz(m, &state->generator_locked);
}

void machine_clear_counts(machine *m)
{
    m->rt.counts = (realtime_counts){0};
}

static void print_digits(FILE *out, const char *name, const chain_half *half)
{
    fprintf(out, "%s ", name);
    for (int i = 0; i < CHAIN_DIGITS; i++)
        fprintf(out, "%X", half->digit[i]);
    fprintf(out, " (%u waiting)", half->waiting);
}

void machine_print_state(machine *m, FILE *out)
{
    machine_state s;

    if (!m->rt.on) {
        fprintf(out, "the real-time model is off\n");
        return;
    }
    machine_get_state(m, &s);
    fprintf(out, "generator: %s, %.0f Hz, %.1f dBm at BNC, FM %.2f kHz, AM %.1f %%, tone %.1f Hz\n",
            s.generator_locked ? "locked" : "NOT LOCKED", s.generator_hz, s.generator_dbm, s.generator_fm_khz,
            s.generator_am_percent, s.generator_tone_hz);
    print_digits(out, "dividers: coarse", &m->rt.chain.half[COARSE]);
    print_digits(out, ", fine", &m->rt.chain.half[FINE]);
    fprintf(out, ", %u read cycles, %u digits lost\n", s.counts.synth_cycles, s.counts.synth_digits_lost);
    fprintf(out, "AF generator: %s, %.1f Hz\n", s.af_generator_locked ? "locked" : "NOT LOCKED", s.af_generator_hz);
    fprintf(out, "receiver: %s, oscillator %.0f Hz, IF %.0f Hz, 20 dB pad %s\n", s.receiver_tuned ? "tuned" : "NOT TUNED",
            s.receiver_hz, s.if_hz, s.pad_in ? "in" : "out");
    fprintf(out, "signal: %.0f Hz, %.4g mW at the detector\n", s.signal_hz, s.signal_mw);
    fprintf(out, "counter 2: %s, gate %s, %u starts, %u of them while it was running\n",
            s.gate_running ? "running" : "stopped", s.gate_open ? "open" : "closed", s.counts.gate_starts,
            s.counts.gate_restarts);
    fprintf(out, "ADC: %u conversions, %u aborted, %u reads too early, %u times switched while converting\n",
            s.counts.conversions, s.counts.aborted, s.counts.read_unfinished, s.counts.switched);
}
