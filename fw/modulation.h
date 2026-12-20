/* Modulation source and level control. */
#ifndef MODULATION_H
#define MODULATION_H

#include <stdint.h>

typedef struct {
    uint32_t freq;        /* modulation frequency in 0.1 Hz */
    uint32_t deviation;   /* FM deviation in 0.1 Hz, or the PM depth in 0.0001 rad */
    uint8_t am_percent;   /* AM depth in percent */
    uint8_t am;           /* non-zero for AM */
    uint8_t pm;           /* non-zero for PM; with am and pm both zero it is FM */
    uint8_t off;          /* non-zero when the modulation is switched off */
    uint8_t sat_on;       /* the sub-audible tone is mixed in, from the variable oscillator */
    uint32_t sat_freq;    /* 0.1 Hz */
    uint32_t sat_level;   /* 0.1 Hz of deviation, or percent AM */
} modulation_state;

/*
 * PM uses the frequency modulator through a pre-emphasis network. The DAC count is that of FM
 * with 1 rad standing for 1 kHz of deviation, which is why PM keeps its depth in the deviation
 * field. At a modulation frequency of 1 kHz both give the same signal.
 */
#define PM_UNITS_PER_RAD 10000u

/* The sub-audible tone. */
#define SAT_FREQ_MIN 200u      /* 20 Hz in 0.1 Hz */
#define SAT_FREQ_MAX 200000u   /* 20 kHz */
#define SAT_LEVEL_MAX 25500u   /* 0.1 Hz of deviation, or 0.0001 rad */

/* Programs the PLL that clocks the variable oscillator, at power-on and on a device clear. Uses the
 * register of the AF count, so modulation_apply must follow. */
void modulation_init(void);

void modulation_apply(const modulation_state *state);

/* Modulation off and every audio source at zero, the AF generator output too. */
void modulation_silence(void);

/* Selects the AF path setting used while a transmitter is measured. */
void modulation_set_transmit(uint8_t transmit);

/* Low nibble of REG_AF_SWITCHING while transmitting, set by the AF generator level range. */
void modulation_set_transmit_nibble(uint8_t nibble);

#endif
