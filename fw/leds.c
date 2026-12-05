#include "leds.h"

#include "hal.h"
#include "keys.h"
#include "regs.h"

#define KEY_COLS_IDLE 0x00u /* all columns low, as keys_scan leaves them, so a key press is seen */

static uint8_t shown;
static uint8_t written;

void leds_set(uint8_t mask, uint8_t value)
{
    uint8_t next = (uint8_t)((shown & (uint8_t)~mask) | (value & mask));

    if (written && next == shown)
        return;
    shown = next;
    written = 1;

    /* The order of the original. The LED latch may take its data from the column lines, so
     * the byte goes to both. The column write can set the key-pressed latch, which is cleared
     * afterwards. The original disables interrupts around this because its key scan runs in
     * an interrupt; here keys are only scanned from the main loop, as this function is. */
    hal_write(REG_KEY_COLS, shown);
    hal_write(REG_LEDS, shown);
    hal_write(REG_KEY_COLS, KEY_COLS_IDLE);
    keys_rearm();
}
