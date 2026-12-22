/*
 * The store of hal.h: the last 4 KB sector of the board's flash, for the frequency response table of
 * the RF generator. The linker keeps the program out of it (CMakeLists.txt), and `picotool load`
 * erases only the sectors that the image covers, so a new firmware leaves the table alone.
 *
 * Erasing and writing the flash stops XIP: no code or data may come from flash meanwhile. The
 * firmware runs on core 0 only and does not use pico_multicore, so flash_safe_execute just disables
 * the interrupts of this core; the SDK's flash_range_erase and flash_range_program run from RAM.
 * During that time (about 45 ms to erase, under 1 ms per page written; at worst some 0.4 s):
 * - the bus to the instrument is idle. bus_flush lets the queued cycles finish first; the PIO state
 *   machine then waits for the next word with ALE low and /RD, /WR high, and the instrument keeps
 *   the state its registers hold. Nothing in the instrument needs the processor in that time;
 * - the screen keeps what it shows, keys are not read, GPIB handshakes wait;
 * - an edge of the VARIABLE control or of the reset line stays latched in the GPIO interrupt and is
 *   handled afterwards: a reset is not lost, knob steps are (several edges count as one);
 * - USB is not served: the controller answers the host with NAK, which retries, and timer alarms
 *   come late.
 */
#include <string.h>

#include "pico/flash.h"
#include "pico/stdlib.h"
#include "hardware/flash.h"

#include "../hal.h"
#include "hal_rp2350.h"

#define STORE_OFFSET (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)
#define SAFE_ENTER_EXIT_MS 100u /* only used with a second core */

_Static_assert(HAL_STORE_SIZE == FLASH_SECTOR_SIZE, "the store is one flash sector");

static const uint8_t *store_data(void)
{
    return (const uint8_t *)(XIP_BASE + STORE_OFFSET);
}

void hal_store_read(uint16_t offset, uint8_t *data, uint16_t length)
{
    if ((uint32_t)offset + length > HAL_STORE_SIZE) {
        memset(data, 0xFF, length);
        return;
    }
    memcpy(data, store_data() + offset, length);
}

/* In RAM, as the flash cannot be read while it is written. Whole pages. */
static uint8_t pages[HAL_STORE_SIZE];
static uint32_t page_bytes;

static void erase_and_program(void *unused)
{
    (void)unused;
    flash_range_erase(STORE_OFFSET, FLASH_SECTOR_SIZE);
    if (page_bytes)
        flash_range_program(STORE_OFFSET, pages, page_bytes);
}

uint8_t hal_store_write(const uint8_t *data, uint16_t length)
{
    if (length > HAL_STORE_SIZE)
        return 0;
    page_bytes = (length + FLASH_PAGE_SIZE - 1u) / FLASH_PAGE_SIZE * FLASH_PAGE_SIZE;
    memset(pages, 0xFF, page_bytes);
    if (length)
        memcpy(pages, data, length);

    bus_flush();
    uint64_t start = time_us_64();
    int result = flash_safe_execute(erase_and_program, NULL, SAFE_ENTER_EXIT_MS);
    uint32_t took_us = (uint32_t)(time_us_64() - start);

    debug_printf("flash store: %u bytes, result %d, everything stood for %lu us\n", length, result,
                 (unsigned long)took_us);
    if (result != PICO_OK)
        return 0;
    for (uint32_t i = 0; i < HAL_STORE_SIZE; i++)
        if (store_data()[i] != (i < length ? data[i] : 0xFFu))
            return 0;
    return 1;
}
