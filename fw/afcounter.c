#include "afcounter.h"

#include "hal.h"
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

#define MAX_HZ 200000.0 /* ten times the audio range: above it, a period is a glitch */

static struct {
    uint8_t samples, reported_none, maybe_none;
    uint16_t last_count;
    uint32_t last_poll, reading_since, last_period;
    double sum, hz;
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
    counter.sum = counter.hz = 0.0;
    counter.maybe_none = 0;
}

double afcounter_hz(void)
{
    return counter.hz;
}

/*
 * The counter stands at 2 without edges, but also for a moment (0.2 us, 2 us below about 800 Hz)
 * after every edge. One 2 therefore tells nothing: the caller waits for the next one. The first edge
 * after a pause copies the 2 to the hold register, so a period of 2 is not a measured one.
 */
uint8_t afcounter_sample(double *hz)
{
    uint16_t period = read_hold();
    uint8_t range = hal_read(REG_STATUS) & STATUS_RANGE_MASK;
    hal_write(REG_TIMER_CONTROL, CMD_SAVE_COUNTER3);
    uint16_t count = read_hold();

    uint8_t stale = period == counter.last_count;
    counter.last_count = count;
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
    return *hz <= MAX_HZ;
}

uint8_t afcounter_poll(void)
{
    uint32_t now = hal_micros();

    if ((uint32_t)(now - counter.last_poll) < POLL_INTERVAL_US)
        return 0;
    counter.last_poll = now;

    double hz;
    uint8_t seen = afcounter_sample(&hz);

    if (seen && hz == 0.0) { /* two 2 in a row: no edges */
        if (counter.reported_none || (uint32_t)(now - counter.last_period) < NO_SIGNAL_US)
            return 0;
        counter.reported_none = 1;
        counter.samples = 0;
        counter.reading_since = now;
        counter.sum = counter.hz = 0.0;
        return 1;
    }
    if (seen) {
        counter.reported_none = 0;
        counter.last_period = now;
        counter.sum += hz;
        counter.samples++;
    }
    if (!counter.samples) {
        counter.reading_since = now;
        return 0;
    }
    if ((uint32_t)(now - counter.reading_since) < READING_US)
        return 0;
    counter.hz = counter.sum / counter.samples;
    counter.sum = 0.0;
    counter.samples = 0;
    counter.reading_since = now;
    return 1;
}
