/* RF frequency counter. */
#ifndef RFCOUNTER_H
#define RFCOUNTER_H

#include <stdint.h>

/* Programs the Am9513 timer chip; the AF counter and timebase depend on this as well. */
void rfcounter_init(void);

/* Starts a new measurement, whatever state the counter is in. Within the wait that
 * rfcounter_start_after set, the start comes when the wait is over. */
void rfcounter_start(void);

/* Starts a new measurement once the given time has passed, without waiting here: relays that
 * switch the input are still moving, and a gate open then counts too little. */
void rfcounter_start_after(uint32_t us);

/* The same for a signal that may be another one than before: at a resolution of 1 Hz with the coarse gate of 0.4 s
 * first, because the fine one that the last signal left behind takes a second. */
void rfcounter_search_after(uint32_t us);

/* Returns 1 and stores the frequency in Hz when a new measurement is complete. */
uint8_t rfcounter_poll(double *hz);

/* Hertz per count of the last reading: 1 with the long fine gate, otherwise 10. */
uint8_t rfcounter_resolution_hz(void);

/* Changes bits of REG_RF_CONTROL (E006), which other functions share. */
void rfcounter_set_control(uint8_t mask, uint8_t value);

#endif
