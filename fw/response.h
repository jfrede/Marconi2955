/*
 * Frequency response correction of the RF generator. Not in the original.
 *
 * The level calibration in the EEPROM (R32, F700-F716) holds at 300 MHz and acts on every frequency
 * alike. A table in the board's own flash (hal_store_read) gives, for some frequencies, how much the
 * level has to be raised there to match 300 MHz, in 0.01 dB; between two points it is interpolated
 * linearly, below the first and above the last point there is no correction. The table belongs to
 * one instrument: it carries a fingerprint of the instrument's EEPROM and is not used in another one.
 * The format is in docs/data-formats.md, the GPIB commands in docs/gpib.md.
 */
#ifndef RESPONSE_H
#define RESPONSE_H

#include <stdint.h>

#define RESPONSE_MAX_POINTS 64u
#define RESPONSE_MIN_POINTS 2u
#define RESPONSE_LIMIT 2000 /* the largest correction, 20 dB in 0.01 dB */
#define RESPONSE_MAX_KHZ 2000000u

typedef enum {
    RESPONSE_NONE,             /* no table: the sector is erased, or holds something else */
    RESPONSE_ACTIVE,           /* a table for this instrument, in use */
    RESPONSE_OFF,              /* a table for this instrument, switched off until power-on (GPIB FO0) */
    RESPONSE_BAD_CRC,          /* a table whose check sum does not match */
    RESPONSE_INVALID,          /* a table of another version, or with points out of order or range */
    RESPONSE_OTHER_INSTRUMENT, /* a table written in an instrument with other calibration data */
} response_state;

/* At power-on: reads the table and the instrument's fingerprint, and decides whether it is used. */
void response_load(void);

response_state response_status(void);
/* The state in upper case for the HELP page and GPIB, such as "ACTIVE" or "BAD CRC". */
const char *response_status_text(void);

/* The correction at a generator frequency in 10 Hz: 0.01 dB by which the level is raised. 0 without
 * an active table, and outside its first and last point. */
int16_t response_correction(int32_t freq_10hz);

/* Switches an active table off (0) or on again; until power-on, nothing is written. */
void response_enable(uint8_t on);

/* The points of the table as stored, also when it is not used (for a backup); 0 when it has none. */
uint8_t response_points(void);
uint8_t response_point(uint8_t index, uint32_t *khz, int16_t *correction);
uint32_t response_stored_fingerprint(void);
/* The fingerprint of this instrument: CRC-32 of the EEPROM from F717 to F7FF without the user's
 * own bytes there (accessories, nonvolatile.h), which the level calibration does not write. */
uint32_t response_fingerprint(void);

/* A new table is collected in RAM point by point, then written as a whole. A point out of order or
 * range returns 0 and spoils the collection until response_stage_clear. */
void response_stage_clear(void);
uint8_t response_stage_add(uint32_t khz, int32_t correction);
/* Whether the collection is a table of count points that can be written. */
uint8_t response_stage_ready(uint8_t count);
/* Writes the collected table, if it has count points, with the fingerprint of this instrument, and
 * uses it. Returns 1 when it reads back as an active table. */
uint8_t response_write(uint8_t count);
/* Erases the table. Returns 1 when the sector reads back erased. */
uint8_t response_erase(void);

#endif
