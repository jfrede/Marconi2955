/*
 * Receiver sensitivity: the search for the generator level at which a receiver under test gives
 * a set SINAD or S/N. Not in the original firmware.
 *
 * The search starts at S9. There the receiver's audio must be about 1 V, and the SINAD or S/N
 * above the target; for SINAD the tone must be 1 kHz, the frequency of the notch. (S/N needs no
 * notch, and its noise measurement switches the modulation off, which upsets the AF counter.)
 * Then the level moves towards the target: in large steps while the reading is far from it, and
 * with more readings averaged and a gain that falls step by step once it is close, so that a
 * noisy reading near the sensitivity settles. The search stops when the level hardly moves any
 * more.
 *
 * Levels are in 0.1 dBm, the target in 0.1 dB, times in milliseconds.
 */
#ifndef SENSITIVITY_H
#define SENSITIVITY_H

#include <stdint.h>

typedef enum {
    SENS_OFF,
    SENS_CHECKING,   /* at S9, until the receiver's audio is right */
    SENS_SEARCHING,
    SENS_FOUND,
    SENS_LIMIT,      /* the level range ends before the target */
    SENS_UNSTEADY,   /* the reading did not come close to the target */
    SENS_NO_S9,      /* S9 lies outside the level range */
} sens_phase;

/* What is wrong at S9; several at once are possible. */
#define SENS_AF_LOW 0x01u    /* turn the receiver's volume up */
#define SENS_AF_HIGH 0x02u   /* turn it down */
#define SENS_AF_FREQ 0x04u   /* the tone is not 1 kHz (SINAD only) */
#define SENS_RATIO_LOW 0x08u /* SINAD or S/N at S9 not above the target */
#define SENS_NO_READING 0x10u /* the modulation is off, so there is no SINAD or S/N */

/* The lowest and highest target. */
#define SENS_TARGET_MIN 10   /* 1 dB */
#define SENS_TARGET_MAX 400  /* 40 dB */

/* Starts a search for a SINAD, or with sn for an S/N. Returns the level to set: S9, or the
 * present level if S9 is out of range. */
int16_t sens_start(int16_t target, uint8_t sn, int16_t present, int16_t s9, int16_t min, int16_t max, uint32_t now);

void sens_stop(void);
sens_phase sens_phase_now(void);

/* The problems found by the last check at S9, before the search; 0 while none is known. */
uint8_t sens_problems(void);

/* 1 once the first check at S9 is complete. */
uint8_t sens_checked(void);

int16_t sens_target(void);

/*
 * A new reading: AF volts, AF frequency in Hz, the unsmoothed SINAD or S/N in dB, and whether
 * that value is valid. Returns 1 when the level or what the search shows has changed; *level
 * is then the level to set.
 */
uint8_t sens_reading(double volts, double hz, double ratio_db, uint8_t valid, uint32_t now, int16_t *level);

#endif
