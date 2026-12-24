#include "rfcounter.h"

#include "control.h"
#include "hal.h"
#include "params.h"
#include "regs.h"

#define STATUS_GATE_DONE 0x04u
#define CMD_POINT_COUNTER2_HOLD 0x12u
#define CMD_ARM_COUNTER2 0x22u
#define CMD_LOAD_COUNTER2 0x42u
#define CMD_DISARM_COUNTER2 0xC2u
#define CMD_SET_OUTPUT2 0xEAu

/* The gate opens up to 0.3 ms after the start, and until then the status still says "done". */
#define GATE_OPENS_US 1000u

#define CONTROL_COUNTERS_ENABLE 0x01u
#define RF_CONTROL_RUN 0x10u
#define RF_CONTROL_FINE 0x04u
#define RF_CONTROL_DEFAULT 0x10u

#define DIGITS 9u
#define SELECT_CLEAR 0xF0u
/* How long a digit number stays before the digit is read, and the clear pulse: as in the original. The counter is a
 * custom chip without a data sheet. 3.4 us are enough in one instrument, which says nothing about others. */
#define DIGIT_US 83u

#define GATE_FINE_LONG 10000u
#define GATE_FINE_SHORT 1000u
#define GATE_COARSE 4000u

#define FINE_MAX_HZ 200000000.0
#define FINE_MIN_HZ 400000.0
#define STABLE_HZ 1000.0
#define UNSTABLE_READINGS 4u

/* Am9513 setup: pairs of register (0 data, 1 command) and value. */
static const uint8_t timer_setup[][2] = {
    {1, 0xFF}, {1, 0x5F}, {1, 0x01}, {1, 0xDF}, {1, 0x17}, {0, 0xC0}, {0, 0x8A}, {1, 0x01},
    {0, 0x21}, {0, 0x0D}, {0, 0x00}, {0, 0x01}, {0, 0x00}, {0, 0x00},
    {0, 0x42}, {0, 0x02}, {0, 0x02}, {0, 0x00}, {0, 0x90}, {0, 0x01},
    {0, 0xA9}, {0, 0xC3}, {0, 0x01}, {0, 0x00}, {0, 0x00}, {0, 0x00},
    {0, 0x21}, {0, 0xF4}, {0, 0x0F}, {0, 0x00}, {0, 0x00}, {0, 0x00},
    {0, 0x25}, {0, 0x15}, {0, 0x0F}, {0, 0x00}, {0, 0x00}, {0, 0x00},
    {1, 0x5F}, {1, 0xEA}, {1, 0x3F},
};

static struct {
    uint8_t control;
    uint8_t coarse;
    uint8_t unstable_left;
    uint8_t resolution_hz;
    double last_hz;
    uint32_t started_at;  /* in microseconds */
    uint8_t opening;      /* the gate may not be open yet */
    uint8_t start_pending; /* no gate until settle_us have passed since settle_from */
    uint32_t settle_from, settle_us;
} rf;

void rfcounter_set_control(uint8_t mask, uint8_t value)
{
    rf.control = (uint8_t)((rf.control & (uint8_t)~mask) | (value & mask));
    hal_write(REG_RF_CONTROL, rf.control);
}

static void load_gate(uint16_t count, uint8_t fine)
{
    rf.coarse = !fine;
    hal_write(REG_TIMER_CONTROL, CMD_POINT_COUNTER2_HOLD);
    control_set(CONTROL_COUNTERS_ENABLE, 0);
    hal_write(REG_TIMER_DATA, (uint8_t)count);
    hal_write(REG_TIMER_DATA, (uint8_t)(count >> 8));
    control_set(CONTROL_COUNTERS_ENABLE, CONTROL_COUNTERS_ENABLE);
    rfcounter_set_control(RF_CONTROL_FINE, fine ? RF_CONTROL_FINE : 0);
}

static void select_coarse(void) { load_gate(GATE_COARSE, 0); }

static void select_fine(void)
{
    load_gate(hal_read(PARAM_COUNTER_FINE) ? GATE_FINE_LONG : GATE_FINE_SHORT, 1);
}

/*
 * Sets the gate timer up from scratch every time: a start while it still runs can leave the gate open
 * for good. It is loaded twice because the first load of a count of 1 starts an overflow, which
 * the second one ends. Clearing the count comes after that, so that only the new gate counts.
 */
static void start_gate(void)
{
    control_set(CONTROL_COUNTERS_ENABLE, 0);
    hal_write(REG_TIMER_CONTROL, CMD_DISARM_COUNTER2);
    hal_write(REG_TIMER_CONTROL, CMD_LOAD_COUNTER2);
    hal_write(REG_TIMER_CONTROL, CMD_LOAD_COUNTER2);
    hal_write(REG_TIMER_CONTROL, CMD_SET_OUTPUT2);
    rfcounter_set_control(RF_CONTROL_RUN, 0); /* while this bit is set, the clear pulse does not arrive */
    hal_write(REG_RF_SELECT, SELECT_CLEAR);
    hal_delay_us(DIGIT_US);
    hal_write(REG_RF_SELECT, 0);
    rfcounter_set_control(RF_CONTROL_RUN, RF_CONTROL_RUN);
    hal_write(REG_TIMER_CONTROL, CMD_ARM_COUNTER2);
    control_set(CONTROL_COUNTERS_ENABLE, CONTROL_COUNTERS_ENABLE);
    rf.started_at = hal_micros();
    rf.opening = 1;
}

static uint8_t settling(void)
{
    return rf.start_pending && (uint32_t)(hal_micros() - rf.settle_from) < rf.settle_us;
}

void rfcounter_start(void)
{
    if (settling())
        return;
    rf.start_pending = 0;
    start_gate();
}

void rfcounter_start_after(uint32_t us)
{
    rf.start_pending = 1;
    rf.settle_from = hal_micros();
    rf.settle_us = us;
}

void rfcounter_search_after(uint32_t us)
{
    if (hal_read(PARAM_COUNTER_FINE)) /* the short fine gate is quicker than the coarse one */
        select_coarse();
    rfcounter_start_after(us);
}

void rfcounter_init(void)
{
    rf.control = RF_CONTROL_DEFAULT;
    rf.unstable_left = UNSTABLE_READINGS;
    rf.last_hz = 0.0;
    rf.start_pending = 0;
    hal_write(REG_RF_CONTROL, rf.control);
    for (uint8_t i = 0; i < sizeof timer_setup / sizeof timer_setup[0]; i++)
        hal_write(timer_setup[i][0] ? REG_TIMER_CONTROL : REG_TIMER_DATA, timer_setup[i][1]);
    control_set(CONTROL_COUNTERS_ENABLE, CONTROL_COUNTERS_ENABLE);
    select_coarse();
    rfcounter_start();
}

uint8_t rfcounter_poll(double *hz)
{
    if (rf.start_pending) {
        if (!settling())
            rfcounter_start();
        return 0;
    }
    /* Not a wait for the status to become 0: between two calls the gate may open and close. */
    if (rf.opening && (uint32_t)(hal_micros() - rf.started_at) < GATE_OPENS_US)
        return 0;
    rf.opening = 0;
    if (!(hal_read(REG_TIMER_CONTROL) & STATUS_GATE_DONE))
        return 0;

    hal_write(REG_RF_SELECT, 0);
    rfcounter_set_control(RF_CONTROL_RUN, 0);

    uint32_t count = 0, weight = 1;
    for (uint8_t digit = 0; digit < DIGITS; digit++) {
        hal_write(REG_RF_SELECT, (uint8_t)(digit << 4));
        hal_delay_us(DIGIT_US);
        count += (uint32_t)(hal_read(REG_RF_DATA) & 0x0Fu) * weight;
        weight *= 10;
    }

    /* The long fine gate counts single hertz, the other gates tens of hertz. */
    uint8_t single_hertz = !rf.coarse && hal_read(PARAM_COUNTER_FINE);
    rf.resolution_hz = single_hertz ? 1u : 10u;
    double value = count * (double)rf.resolution_hz;

    if (value > FINE_MAX_HZ || value < FINE_MIN_HZ) {
        /* Far out of the fine range: count faster so that the search does not stall. */
        if (!rf.coarse)
            select_coarse();
        rf.unstable_left = UNSTABLE_READINGS;
    } else {
        double change = value - rf.last_hz;
        if ((change < 0 ? -change : change) < STABLE_HZ) {
            rf.unstable_left = UNSTABLE_READINGS;
            if (rf.coarse)
                select_fine();
        } else if (--rf.unstable_left == 0) {
            rf.unstable_left = UNSTABLE_READINGS;
            if (!rf.coarse)
                select_coarse();
        }
        rf.last_hz = value;
    }

    rfcounter_start();
    *hz = value;
    return 1;
}

uint8_t rfcounter_resolution_hz(void)
{
    return rf.resolution_hz;
}
