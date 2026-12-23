#include "keys.h"

#include "control.h"
#include "hal.h"
#include "regs.h"

#define NO_ROW 0xFFu
#define POWER_ON_STABLE_US 40000u /* the same key for this long before a key held at power-on counts, as in the original */
#define POWER_ON_LIMIT_US 1000000u /* a key still not clear after this long counts as none */
#define CONTROL_KEY_LATCH 0x20u  /* EE00 bit 5: a low pulse clears the key-pressed latch */

/* The row and the columns that released it in the last scan, for the debug messages. */
static uint8_t scan_row, scan_columns;

static uint8_t read_rows(uint8_t columns)
{
    hal_write(REG_KEY_COLS, columns);
    hal_delay_us(KEYS_SETTLE_US);
    return hal_read(REG_KEY_ROWS);
}

uint8_t keys_scan(void)
{
    uint8_t code = 0;

    scan_columns = 0;
    /* Driving all columns low pulls down the row of a held key. */
    uint8_t rows = read_rows(0x00);
    if (rows == NO_ROW)
        return 0;

    /* Two rows low: two keys in one column. */
    if ((uint8_t)~rows & ((uint8_t)~rows - 1u))
        return KEYS_MULTIPLE;

    uint8_t row = 0;
    while (rows & (1u << row))
        row++;
    scan_row = row;

    /* Raising only the held key's column releases its row. All columns are tried: a worn contact can read
     * open for a moment while another column is raised, and the first column that seems to release the row
     * would then be a key to the left. The answer counts only when exactly one column releases it. */
    uint8_t releasing = 0;

    for (uint8_t col = 0; col < 8; col++) {
        if (read_rows((uint8_t)(1u << col)) == NO_ROW) {
            code = (uint8_t)(row * 8u + col + 1u);
            scan_columns |= (uint8_t)(1u << col);
            releasing++;
        }
    }
    hal_write(REG_KEY_COLS, 0x00);
    if (releasing > 1u)
        return KEYS_UNSURE;
    return releasing ? code : KEYS_MULTIPLE; /* no column releases the row: several keys */
}

/* A scan that is not sure counts as nothing. A fault in the keyboard, a contact that never gives a clear or a steady
 * reading, does not stop the start: after a while the answer is no key. */
uint8_t keys_read(void)
{
    uint32_t start = hal_micros(), since = start;
    uint8_t code = KEYS_UNSURE;

    for (;;) {
        uint32_t now = hal_micros();

        if ((uint32_t)(now - start) >= POWER_ON_LIMIT_US)
            return 0;
        if (code != KEYS_UNSURE && (uint32_t)(now - since) >= POWER_ON_STABLE_US)
            return code == KEYS_MULTIPLE ? 0 : code;

        uint8_t again = keys_scan();

        if (again != KEYS_UNSURE && again != code) {
            code = again;
            since = hal_micros();
        }
    }
}

int8_t keys_digit(uint8_t code)
{
    static const uint8_t digit_keys[10] = {KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9};

    for (int8_t digit = 0; digit < 10; digit++)
        if (digit_keys[digit] == code)
            return digit;
    return -1;
}

/* Clears the latch. A key that is down does not always set it again: the scans are far too short for the RC in
 * front of the latch (470 ohm, 4.7 uF), and so is a contact that opens for less than about 2 ms. */
static void rearm_and_look(void)
{
    keys_rearm();
    keys_scan();
}

/* Between a key press and 30 ms after it was let go: the key that counted, and when a key was last
 * seen. The latch only wakes the scanning, which goes on until it has been quiet for as long. */
static struct {
    uint8_t held, candidate, awake;
    uint32_t candidate_since, last_seen, last_scan, last_latched;
} poll;

/* What the scans of one press saw until a key counted, for the debug messages (DG1): scans that were clear,
 * unsure (more than one column released the row), open (no row low) or saw several keys, and the columns
 * that released the row in all of them and in any. */
static struct {
    uint8_t active, row, columns_all, columns_any;
    uint16_t clear, unsure, open, multiple;
    uint32_t since;
} seen;

static void note_scan(uint8_t code, uint32_t now)
{
    if (!seen.active) {
        if (code == 0)
            return;
        seen.active = 1;
        seen.since = now;
        seen.clear = seen.unsure = seen.open = seen.multiple = 0;
        seen.columns_all = 0xFFu;
        seen.columns_any = 0;
        seen.row = scan_row;
    }
    if (code == 0) {
        seen.open++;
    } else if (code == KEYS_MULTIPLE) {
        seen.multiple++;
    } else {
        if (code == KEYS_UNSURE)
            seen.unsure++;
        else
            seen.clear++;
        seen.columns_all &= scan_columns;
        seen.columns_any |= scan_columns;
    }
}

/* code 0: a key was down and has gone without counting. */
static void report_press(uint8_t code, uint32_t now)
{
    hal_debug("key %u %s after %lu us: scans %u clear, %u unsure, %u open, %u several; row %u, columns %02X in all, "
              "%02X in any\n", (unsigned)code, code ? "counted" : "NOT counted", (unsigned long)(now - seen.since),
              (unsigned)seen.clear, (unsigned)seen.unsure, (unsigned)seen.open, (unsigned)seen.multiple,
              (unsigned)seen.row, (unsigned)seen.columns_all, (unsigned)seen.columns_any);
    seen.active = 0;
}

uint8_t keys_poll(uint8_t latched)
{
    uint32_t now = hal_micros();

    if (seen.active && !poll.held && (uint32_t)(now - poll.last_seen) >= KEYS_RELEASE_QUIET_US)
        report_press(0, now);
    if (latched) {
        poll.awake = 1;
        poll.last_latched = now;
    } else if ((uint32_t)(now - poll.last_latched) >= KEYS_RELEASE_QUIET_US
               && (uint32_t)(now - poll.last_seen) >= KEYS_RELEASE_QUIET_US) {
        poll.awake = 0;
    }
    if (!poll.awake && !poll.held)
        return 0; /* no key for a while: do not scan */
    if (poll.last_scan && (uint32_t)(now - poll.last_scan) < KEYS_SCAN_INTERVAL_US)
        return 0;
    poll.last_scan = now ? now : 1u;

    uint8_t code = keys_scan();
    /* No key for longer than a press needs: a key now is a new press, not the one before. */
    uint8_t new_press = (uint32_t)(now - poll.last_seen) >= KEYS_PRESS_STABLE_US;

    if (!poll.held)
        note_scan(code, now);
    if (code == KEYS_UNSURE) {
        poll.last_seen = now; /* a key is down, which one is not clear: wait for the next scan */
        return 0;
    }
    if (code != 0 && code != KEYS_MULTIPLE)
        poll.last_seen = now;
    if (code == KEYS_MULTIPLE) {
        poll.last_seen = now;
        poll.candidate = 0; /* neither a press nor a release */
        return 0;
    }
    if (code == 0) {
        if (!poll.held) {
            /* A contact that reads open for a moment keeps its time; one that stays open loses it. */
            if (new_press)
                poll.candidate = 0;
            rearm_and_look(); /* contact that bounced open: wait for the next one */
            return 0;
        }
        poll.candidate = 0;
        if ((uint32_t)(now - poll.last_seen) >= KEYS_RELEASE_QUIET_US) {
            poll.held = 0;
            poll.last_scan = 0;
            rearm_and_look();
        }
        return 0;
    }
    if (code == poll.held)
        return 0; /* held, or bouncing after the press */
    if (code != poll.candidate || new_press) {
        poll.candidate = code;
        poll.candidate_since = now;
    }
    if ((uint32_t)(now - poll.candidate_since) < KEYS_PRESS_STABLE_US)
        return 0;
    poll.held = code;
    poll.candidate = 0;
    if (seen.active)
        report_press(code, now);
    return code;
}

void keys_rearm(void)
{
    control_set(CONTROL_KEY_LATCH, 0);
    control_set(CONTROL_KEY_LATCH, CONTROL_KEY_LATCH);
}
