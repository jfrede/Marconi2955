/* RF frequency counter. */
#ifndef RFCOUNTER_H
#define RFCOUNTER_H

#include <stdint.h>

/* Programs the Am9513 timer chip; the AF counter and timebase depend on this as well. */
void rfcounter_init(void);

/* Starts a new measurement, whatever state the counter is in. */
void rfcounter_start(void);

/* Returns 1 and stores the frequency in Hz when a new measurement is complete. */
uint8_t rfcounter_poll(double *hz);

/* Hertz per count of the last reading: 1 with the long fine gate, otherwise 10. */
uint8_t rfcounter_resolution_hz(void);

/* Changes bits of REG_RF_CONTROL (E006), which other functions share. */
void rfcounter_set_control(uint8_t mask, uint8_t value);

#endif
