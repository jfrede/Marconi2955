#include "sensitivity.h"

#include <math.h>

/* The receiver's audio at S9. The SINAD meter is specified from 100 mV for 40 dB, and small receivers
 * often give no more than a few hundred millivolts at full volume. */
#define AF_VOLTS_MIN 0.1
#define AF_VOLTS_MAX 3.0
#define AF_HZ_NOMINAL 1000.0
#define AF_HZ_TOLERANCE 100.0

/* After a level change: the receiver and a measurement cycle that was running have to settle. */
#define SETTLE_MS 300u
#define SETTLE_READINGS 2u

/* Far from the target: few readings, steps up to 20 dB, the slope learnt from the last step. */
#define COARSE_READINGS 3u
#define COARSE_STEP_MAX 20.0
#define COARSE_MAX 15u
#define SLOPE_START 1.0  /* dB of SINAD per dB of level, about right for most receivers */
#define SLOPE_MIN 0.5
#define SLOPE_MAX 4.0    /* FM just above its threshold */
#define SLOPE_SPAN_MIN 3.0 /* a shorter step says little about the slope in a noisy reading */
#define GAIN 0.8         /* a little less than the full step, against overshoot */

/* Close to the target: more readings, and a gain that falls with each step. */
#define FINE_WITHIN 3.0
#define FINE_READINGS 8u
#define FINE_STEP_MAX 3.0
#define FINE_MAX 10u
#define STOP_STEP 0.2    /* two steps in a row below this end the search */
#define STOP_STEPS 2u
#define BLOCKED_MAX 2u   /* steps in a row against a level limit */

static struct {
    sens_phase phase;
    int16_t target, level, min, max;
    uint8_t sn;
    uint32_t changed_at;
    uint8_t readings_since_change;
    uint8_t count;
    double sum_volts, sum_hz, sum_ratio;
    uint8_t valid;
    uint8_t problems, checked;
    uint8_t coarse_steps, fine_steps, small_steps, blocked;
    uint8_t have_previous;
    int16_t previous_level;
    double previous_ratio, slope;
} sens;

static void restart_average(void)
{
    sens.count = 0;
    sens.sum_volts = sens.sum_hz = sens.sum_ratio = 0.0;
    sens.valid = 1;
}

static void level_changed(uint32_t now)
{
    sens.changed_at = now;
    sens.readings_since_change = 0;
    restart_average();
}

int16_t sens_start(int16_t target, uint8_t sn, int16_t present, int16_t s9, int16_t min, int16_t max, uint32_t now)
{
    sens.target = target;
    sens.sn = sn;
    sens.min = min;
    sens.max = max;
    sens.problems = 0;
    sens.checked = 0;
    sens.coarse_steps = sens.fine_steps = sens.small_steps = sens.blocked = 0;
    sens.have_previous = 0;
    sens.slope = SLOPE_START;
    if (s9 < min || s9 > max) {
        sens.phase = SENS_NO_S9;
        sens.level = present;
        return present;
    }
    sens.phase = SENS_CHECKING;
    sens.level = s9;
    level_changed(now);
    return s9;
}

void sens_stop(void)
{
    sens.phase = SENS_OFF;
}

sens_phase sens_phase_now(void) { return sens.phase; }
uint8_t sens_problems(void) { return sens.problems; }
uint8_t sens_checked(void) { return sens.checked; }
int16_t sens_target(void) { return sens.target; }

static uint8_t check_at_s9(double volts, double hz, double ratio)
{
    uint8_t problems = 0;

    if (volts < AF_VOLTS_MIN)
        problems |= SENS_AF_LOW;
    else if (volts > AF_VOLTS_MAX)
        problems |= SENS_AF_HIGH;
    if (!sens.sn && fabs(hz - AF_HZ_NOMINAL) > AF_HZ_TOLERANCE)
        problems |= SENS_AF_FREQ;
    if (!sens.valid)
        problems |= SENS_NO_READING;
    else if (ratio <= sens.target / 10.0)
        problems |= SENS_RATIO_LOW;
    return problems;
}

/* Learns the slope from two coarse steps far enough apart. */
static void learn_slope(double ratio)
{
    if (sens.have_previous) {
        double span = (sens.level - sens.previous_level) / 10.0;

        if (fabs(span) >= SLOPE_SPAN_MIN) {
            double slope = (ratio - sens.previous_ratio) / span;

            if (slope > SLOPE_MAX)
                sens.slope = SLOPE_MAX;
            else if (slope >= SLOPE_MIN)
                sens.slope = slope;
            /* Flatter, as where the receiver's SINAD has reached its limit: keep the last slope. */
        }
    }
    sens.have_previous = 1;
    sens.previous_level = sens.level;
    sens.previous_ratio = ratio;
}

/* One step of the search after a complete average; returns the new level. */
static int16_t search_step(double ratio)
{
    double error = ratio - sens.target / 10.0;
    double step;
    uint8_t fine = fabs(error) < FINE_WITHIN;

    if (fine) {
        sens.fine_steps++;
        step = -GAIN * error / sens.slope / sens.fine_steps;
        if (step > FINE_STEP_MAX)
            step = FINE_STEP_MAX;
        else if (step < -FINE_STEP_MAX)
            step = -FINE_STEP_MAX;
        sens.small_steps = fabs(step) < STOP_STEP ? (uint8_t)(sens.small_steps + 1u) : 0u;
    } else {
        sens.coarse_steps++;
        sens.fine_steps = 0;
        sens.small_steps = 0;
        learn_slope(ratio);
        step = -GAIN * error / sens.slope;
        if (step > COARSE_STEP_MAX)
            step = COARSE_STEP_MAX;
        else if (step < -COARSE_STEP_MAX)
            step = -COARSE_STEP_MAX;
    }

    int32_t level = sens.level + (int32_t)floor(step * 10.0 + 0.5);

    if (level < sens.min || level > sens.max) {
        level = level < sens.min ? sens.min : sens.max;
        if (level == sens.level && ++sens.blocked >= BLOCKED_MAX)
            sens.phase = SENS_LIMIT;
    } else {
        sens.blocked = 0;
    }
    if (sens.small_steps >= STOP_STEPS || sens.fine_steps >= FINE_MAX)
        sens.phase = SENS_FOUND;
    else if (sens.coarse_steps >= COARSE_MAX)
        sens.phase = SENS_UNSTEADY;
    return (int16_t)level;
}

uint8_t sens_reading(double volts, double hz, double ratio_db, uint8_t valid, uint32_t now, int16_t *level)
{
    uint8_t needed;

    if (sens.phase != SENS_CHECKING && sens.phase != SENS_SEARCHING)
        return 0;
    if (sens.readings_since_change < SETTLE_READINGS)
        sens.readings_since_change++;
    if (sens.readings_since_change < SETTLE_READINGS || now - sens.changed_at < SETTLE_MS)
        return 0;

    sens.sum_volts += volts;
    sens.sum_hz += hz;
    sens.sum_ratio += ratio_db;
    sens.valid = (uint8_t)(sens.valid && valid);
    needed = sens.phase == SENS_SEARCHING && sens.fine_steps ? FINE_READINGS : COARSE_READINGS;
    if (++sens.count < needed)
        return 0;

    double ratio = sens.sum_ratio / sens.count;
    uint8_t changed = 0;

    if (sens.phase == SENS_CHECKING) {
        uint8_t problems = check_at_s9(sens.sum_volts / sens.count, sens.sum_hz / sens.count, ratio);

        changed = (uint8_t)(problems != sens.problems || !sens.checked);
        sens.problems = problems;
        sens.checked = 1;
        if (problems) {
            restart_average();
            *level = sens.level;
            return changed;
        }
        sens.phase = SENS_SEARCHING;
        changed = 1;
    }

    int16_t next = search_step(ratio);

    if (sens.phase != SENS_SEARCHING) {
        changed = 1;
    } else if (next != sens.level) {
        sens.level = next;
        level_changed(now);
        changed = 1;
    } else {
        restart_average(); /* the same level again, without waiting */
    }
    *level = sens.level;
    return changed;
}
