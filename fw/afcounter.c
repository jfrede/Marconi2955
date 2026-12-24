#include "afcounter.h"

#include "hal.h"
#include "meter.h"
#include "regs.h"

#define CMD_POINT_COUNTER3_HOLD 0x13u
#define CMD_SAVE_COUNTER3 0xA4u
#define COUNT_NO_EDGES 2u /* the counter holds this value while no input edges arrive */

/* EE00 bits 4-3 report the prescaler the hardware selected for the period measurement. */
#define STATUS_RANGE_MASK 0x18u
#define STATUS_RANGE_LOW 0x00u
#define STATUS_RANGE_HIGH 0x18u

#define CLOCK_RANGE_LOW 500000.0
#define CLOCK_RANGE_MID 5000000.0
#define CLOCK_RANGE_HIGH 50000000.0

/* Times of the display. 20 Hz has a period of 50 ms, so the poll interval must stay well below. */
#define POLL_INTERVAL_US 10000u
#define READING_US 250000u   /* the periods seen over this time make one reading */
#define NO_SIGNAL_US 500000u /* without a period for this long, the reading is "no signal" */

/*
 * A step of the trigger gain makes an edge of its own, and the voltmeter steps it many times a second
 * on its way to the notch filter and back, because the two share a switch. Periods with a step in them
 * do not count, and the reading is the mean of those near the median of the rest.
 */
#define PERIODS_MAX 32u
#define NEAR_MEDIAN 0.05

#define MAX_HZ 200000.0 /* ten times the audio range: above it, a period is a glitch */

static struct {
    uint8_t samples, reported_none, maybe_none, raw_range;
    uint16_t raw_count;
    uint16_t last_count;
    uint32_t last_poll, reading_since, last_period, saved_at;
    uint32_t span_us; /* that the last period took to measure */
    float seen[PERIODS_MAX]; /* sorted, in Hz */
    double hz;
    uint8_t input;    /* meter_counter_input() of the periods seen */
    uint8_t outdated; /* hz is of another input or signal */
} counter;

static uint16_t read_hold(void)
{
    hal_write(REG_TIMER_CONTROL, CMD_POINT_COUNTER3_HOLD);
    uint8_t low = hal_read(REG_TIMER_DATA);
    uint8_t high = hal_read(REG_TIMER_DATA);
    return (uint16_t)(low | ((uint16_t)high << 8));
}

static double clock_for_range(uint8_t range)
{
    if (range == STATUS_RANGE_LOW)
        return CLOCK_RANGE_LOW;
    return range == STATUS_RANGE_HIGH ? CLOCK_RANGE_HIGH : CLOCK_RANGE_MID;
}

void afcounter_init(void)
{
    uint32_t now = hal_micros();

    counter.samples = 0;
    counter.reported_none = 0;
    counter.last_count = COUNT_NO_EDGES;
    counter.last_poll = counter.reading_since = counter.last_period = now;
    counter.hz = 0.0;
    counter.maybe_none = 0;
    counter.input = meter_counter_input();
    counter.outdated = 0;
}

double afcounter_hz(void)
{
    return counter.hz;
}

uint8_t afcounter_outdated(void)
{
    return counter.outdated || counter.input != meter_counter_input();
}

static void set_reading(double hz)
{
    counter.hz = hz;
    counter.outdated = 0;
}

/*
 * The counter stands at 2 without edges, but also for a moment (0.2 us, 2 us below about 800 Hz)
 * after every edge. One 2 therefore tells nothing: the caller waits for the next one. The first edge
 * after a pause copies the 2 to the hold register, so a period of 2 is not a measured one.
 *
 * An edge between reading the hold register and the save puts its period there, and the save writes over
 * it at once; so does an edge between the save and reading what it saved. The counter has started again
 * then, and counts less than at the last save. Over ten periods, which take longer than the time between two
 * looks, the period is what the counter had at the last save, and what it counted since, up to the edge.
 */
uint8_t afcounter_sample(double *hz)
{
    uint16_t period = read_hold();
    uint8_t range = hal_read(REG_STATUS) & STATUS_RANGE_MASK;
    hal_write(REG_TIMER_CONTROL, CMD_SAVE_COUNTER3);
    uint16_t count = read_hold();
    uint32_t saved_at = hal_micros(), since_save = saved_at - counter.saved_at;

    uint8_t stale = period == counter.last_count;
    if (stale && range == STATUS_RANGE_HIGH && count < counter.last_count && count > COUNT_NO_EDGES
        && counter.last_count > COUNT_NO_EDGES) {
        double lost = counter.last_count + CLOCK_RANGE_HIGH / 10.0 * 1e-6 * since_save - count;

        if (lost > count && lost < 65535.0) {
            period = (uint16_t)(lost + 0.5);
            stale = 0;
        }
    }
    counter.saved_at = saved_at;
    counter.last_count = count;
    counter.raw_count = period;
    counter.raw_range = range;
    if (count == COUNT_NO_EDGES) {
        if (!counter.maybe_none) {
            counter.maybe_none = 1;
            return 0;
        }
        *hz = 0.0;
        return 1;
    }
    counter.maybe_none = 0;
    if (stale || period <= COUNT_NO_EDGES)
        return 0;
    *hz = clock_for_range(range) / period;
    if (*hz > MAX_HZ)
        return 0;
    counter.span_us = (uint32_t)((range == STATUS_RANGE_HIGH ? 10e6 : 1e6) / *hz);
    return 1;
}

void afcounter_last_raw(uint16_t *count, uint8_t *range)
{
    *count = counter.raw_count;
    *range = counter.raw_range;
}

static void insert_sorted(float hz)
{
    uint8_t i = counter.samples++;

    for (; i && counter.seen[i - 1u] > hz; i--)
        counter.seen[i] = counter.seen[i - 1u];
    counter.seen[i] = hz;
}

static double mean_near_median(void)
{
    double median = counter.seen[counter.samples / 2u], sum = 0.0;
    uint8_t near = 0;

    for (uint8_t i = 0; i < counter.samples; i++) {
        if (counter.seen[i] < median * (1.0 - NEAR_MEDIAN) || counter.seen[i] > median * (1.0 + NEAR_MEDIAN))
            continue;
        sum += counter.seen[i];
        near++;
    }
    return sum / near; /* the median itself is always among them */
}

uint8_t afcounter_poll(void)
{
    if (counter.input != meter_counter_input())
        afcounter_new_signal();

    uint32_t now = hal_micros();

    if ((uint32_t)(now - counter.last_poll) < POLL_INTERVAL_US)
        return 0;
    /* A period seen now began at most its own length before the last look. */
    uint32_t since_step = now - meter_gain_stepped_at(), since_look = now - counter.last_poll;
    counter.last_poll = now;

    double hz;
    uint8_t seen = afcounter_sample(&hz);

    if (seen && hz == 0.0) { /* two 2 in a row: no edges */
        if (counter.reported_none || (uint32_t)(now - counter.last_period) < NO_SIGNAL_US)
            return 0;
        counter.reported_none = 1;
        counter.samples = 0;
        counter.reading_since = now;
        set_reading(0.0);
        return 1;
    }
    if (seen) {
        counter.reported_none = 0;
        counter.last_period = now;
        if (counter.samples < PERIODS_MAX && since_step > since_look + counter.span_us)
            insert_sorted((float)hz);
    }
    if (!counter.samples) {
        counter.reading_since = now;
        return 0;
    }
    if ((uint32_t)(now - counter.reading_since) < READING_US)
        return 0;
    set_reading(mean_near_median());
    counter.samples = 0;
    counter.reading_since = now;
    return 1;
}

void afcounter_restart(void)
{
    double old;

    counter.outdated = afcounter_outdated();
    counter.input = meter_counter_input();
    (void)afcounter_sample(&old); /* from now on, the period in the hold register counts as seen */
    counter.samples = 0;
    counter.reported_none = counter.maybe_none = 0;
    counter.last_poll = counter.reading_since = counter.last_period = hal_micros();
}

void afcounter_new_signal(void)
{
    afcounter_restart();
    counter.outdated = 1;
}

uint8_t afcounter_finish(void)
{
    double hz;

    if (counter.samples)
        set_reading(mean_near_median());
    else if (afcounter_sample(&hz) && hz == 0.0)
        set_reading(0.0);
    else
        return 0; /* edges, but no whole period without a gain step */
    counter.samples = 0;
    return 1;
}
