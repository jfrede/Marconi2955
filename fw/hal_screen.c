/* Screen timing shared by the targets that run on the instrument's bus. */
#include "hal.h"
#include "regs.h"

#if PICO_ON_DEVICE
#include "hardware/sync.h"

static uint32_t saved_interrupts;
#endif

#define STATUS_SCREEN_SYNC 0x80u
/* A line of 64 us takes about 20 reads of the status; this many cover more than 40 lines. */
#define SYNC_READS 1000u

/* The screen memory may be written right after the sync bit falls; the original does the same. Without the sync, from
 * a fault on the video board, the character is written after a while all the same, so that the keys, GPIB and USB
 * keep working. The original stands still until the sync comes back, with its interrupts off. */
void hal_screen_wait(void)
{
    uint16_t reads = SYNC_READS;

#if PICO_ON_DEVICE
    saved_interrupts = save_and_disable_interrupts();
#endif
    while (!(hal_read(REG_STATUS) & STATUS_SCREEN_SYNC))
        if (!--reads)
            return;
    while (hal_read(REG_STATUS) & STATUS_SCREEN_SYNC)
        if (!--reads)
            return;
}

void hal_screen_done(void)
{
#if PICO_ON_DEVICE
    restore_interrupts(saved_interrupts);
#endif
}
