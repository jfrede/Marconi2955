/* Audio frequency counter: reciprocal period measurement with the Am9513. */
#ifndef AFCOUNTER_H
#define AFCOUNTER_H

#include <stdint.h>

void afcounter_init(void);

/* Call it regularly from the main loop. Returns 1 when a new reading is available. */
uint8_t afcounter_poll(void);

/* Last reading in Hz; 0 when no signal is present. */
double afcounter_hz(void);

/* One period at a time, without averaging, for short tones. Returns 0 if nothing is new;
 * hz is 0 when no edges arrive. */
uint8_t afcounter_sample(double *hz);

#define AFCOUNTER_RANGE_TENS 0x18u /* EE00 bits 4-3: ten periods counted */

/* What the counter held for the last sample: the count and EE00 bits 4-3. */
void afcounter_last_raw(uint16_t *count, uint8_t *range);

#endif
