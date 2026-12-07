/* Amateur radio bands and S units, for the step keys without an increment. */
#ifndef HAM_H
#define HAM_H

#include <stdint.h>

/* Frequencies are in 10 Hz units, levels in 0.1 dBm. */

/* The middle of the nearest band above (direction > 0) or below the frequency that lies within
 * [min, max]; 0 if there is none. */
uint32_t ham_band_step(uint32_t freq, int8_t direction, uint32_t min, uint32_t max);

/* The name of the band the frequency lies in, or 0. */
const char *ham_band_name(uint32_t freq);

/* The level of S9 at a frequency: -73 dBm below 30 MHz, -93 dBm from there (IARU Region 1). */
int16_t ham_s9(uint32_t freq);

/* The nearest S step above (direction > 0) or below the level: S0 to S9 in steps of one S unit,
 * then S9+10 dB to S9+60 dB in steps of 10 dB. Returns 0 if there is none. */
uint8_t ham_s_step(int16_t level, int16_t s9, int8_t direction, int16_t *step);

/* The level in S units, such as S7, S7+2.5dB, S9+20dB or S0-3dB; at most 10 characters. */
void ham_format_s(char *out, int16_t level, int16_t s9);

#endif
