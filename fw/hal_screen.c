/* Screen timing shared by the targets that run on the instrument's bus. */
#include "hal.h"
#include "regs.h"

#if PICO_ON_DEVICE
#include "hardware/sync.h"

static uint32_t saved_interrupts;
#endif

#define STATUS_SCREEN_SYNC 0x80u

/* The screen memory may be written right after the sync bit falls; the original does the same. */
void hal_screen_wait(void)
{
#if PICO_ON_DEVICE
    saved_interrupts = save_and_disable_interrupts();
#endif
    while (!(hal_read(REG_STATUS) & STATUS_SCREEN_SYNC))
        ;
    while (hal_read(REG_STATUS) & STATUS_SCREEN_SYNC)
        ;
}

void hal_screen_done(void)
{
#if PICO_ON_DEVICE
    restore_interrupts(saved_interrupts);
#endif
}
