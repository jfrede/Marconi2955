/* Front panel key matrix. */
#ifndef KEYS_H
#define KEYS_H

#include <stdint.h>

#define KEY_CODE(row, col) ((row) * 8 + (col) + 1)

#define KEY_SELECT KEY_CODE(1, 6)
#define KEY_HELP KEY_CODE(2, 0)
#define KEY_DUPLEX KEY_CODE(7, 0)
#define KEY_RX_EQUALS_TX KEY_CODE(6, 1)
#define KEY_TONES KEY_CODE(3, 0)
#define KEY_RF_GEN KEY_CODE(7, 1)
#define KEY_FREQ KEY_CODE(0, 2)
#define KEY_LEVEL KEY_CODE(6, 2)
#define KEY_DELTA_INCR KEY_CODE(7, 2)
#define KEY_0 KEY_CODE(1, 4)
#define KEY_1 KEY_CODE(0, 3)
#define KEY_2 KEY_CODE(1, 3)
#define KEY_3 KEY_CODE(2, 3)
#define KEY_4 KEY_CODE(3, 3)
#define KEY_5 KEY_CODE(4, 3)
#define KEY_6 KEY_CODE(5, 3)
#define KEY_7 KEY_CODE(6, 3)
#define KEY_8 KEY_CODE(7, 3)
#define KEY_9 KEY_CODE(0, 4)
#define KEY_POINT KEY_CODE(4, 4)
#define KEY_MINUS KEY_CODE(5, 4)
#define KEY_DELETE KEY_CODE(2, 4)
#define KEY_MHZ KEY_CODE(0, 5)
#define KEY_KHZ KEY_CODE(3, 5)
#define KEY_HZ KEY_CODE(1, 5)
#define KEY_DBM KEY_CODE(2, 5)
#define KEY_SET_MOD KEY_CODE(3, 1)
#define KEY_MOD_ON_OFF KEY_CODE(4, 1)
#define KEY_SINAD_SN KEY_CODE(1, 1)
#define KEY_DISTORTION KEY_CODE(5, 1)
#define KEY_AC_DC KEY_CODE(2, 1)
#define KEY_TX KEY_CODE(0, 0)
#define KEY_RX KEY_CODE(6, 0)
#define KEY_AF_GEN KEY_CODE(0, 1)
#define KEY_FM KEY_CODE(6, 5)
#define KEY_PM KEY_CODE(4, 5)
#define KEY_SCOPE KEY_CODE(1, 0)
#define KEY_BAR_CHART KEY_CODE(4, 0)
#define KEY_HOLD_DISPLAY KEY_CODE(5, 0)
#define KEY_DB KEY_CODE(5, 5)
#define KEY_SCOPE_VERT_EXPAND KEY_CODE(3, 6)  /* VERT: arrows outwards, more sensitive */
#define KEY_SCOPE_VERT_COMPRESS KEY_CODE(4, 6)
#define KEY_SCOPE_HORIZ_EXPAND KEY_CODE(3, 7)
#define KEY_SCOPE_HORIZ_COMPRESS KEY_CODE(4, 7)
#define KEY_SCOPE_REPEAT KEY_CODE(7, 6)
#define KEY_SCOPE_SINGLE KEY_CODE(7, 7)
#define KEY_AF_LOW_PASS_300 KEY_CODE(0, 6)
#define KEY_AF_BAND_PASS KEY_CODE(5, 2)
#define KEY_AF_LOW_PASS KEY_CODE(2, 2)
#define KEY_AM_PERCENT KEY_CODE(7, 5)
#define KEY_STORE KEY_CODE(3, 2)
#define KEY_RECALL KEY_CODE(4, 2)
#define KEY_LEVEL_UP KEY_CODE(5, 7)
#define KEY_LEVEL_DOWN KEY_CODE(2, 7)
#define KEY_FREQ_UP KEY_CODE(5, 6)
#define KEY_FREQ_DOWN KEY_CODE(2, 6)

/* How a key press is told from contact bounce, in microseconds. keys_poll counts a key once it has
 * read the same for KEYS_PRESS_STABLE_US, and ignores every key until none was seen for
 * KEYS_RELEASE_QUIET_US. A contact that reads open for less than KEYS_PRESS_STABLE_US meanwhile
 * keeps its time. A shorter press is lost, a longer bounce counts twice. */
#define KEYS_PRESS_STABLE_US 2000u
#define KEYS_RELEASE_QUIET_US 30000u
#define KEYS_SCAN_INTERVAL_US 500u /* between two scans of the matrix while a key is down */
/* From a change of the columns to the reading of the rows. A row that a key pulls down through a contact of some
 * resistance falls slowly, and would still read as let go by the column before. The original leaves about 7 us. */
#define KEYS_SETTLE_US 5u

/* keys_scan returns this when more than one key is held. It is neither a press nor a release. */
#define KEYS_MULTIPLE 0xFFu

/* keys_scan returns this when a key is held but more than one column seemed to release its row: a contact
 * that flickered during the scan. It says nothing; the next scan will tell. */
#define KEYS_UNSURE 0xFEu

/* Returns 0 when no key is held, KEYS_MULTIPLE for several, KEYS_UNSURE for a flickering contact, otherwise row * 8 + column + 1 (1-64). */
uint8_t keys_scan(void);

/* Call it in every pass of the main loop, with the state of the key-pressed signal (RST 6.5). It
 * never waits. Returns the code of a key that has just been pressed, else 0: pass a non-zero code to
 * app_key. It clears the key-pressed latch itself when the keys have been let go. */
uint8_t keys_poll(uint8_t latched);

/* Waits until the matrix reads the same for 40 ms and returns the key, or 0; 0 also when no key reads
 * clearly within 1 s. Only for the keys held at power-on; it blocks. */
uint8_t keys_read(void);
int8_t keys_digit(uint8_t code); /* the digit of a number key, or -1 */
void keys_rearm(void);    /* clears the key-pressed latch */

#endif
