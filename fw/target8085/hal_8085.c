/* Hardware access for the original 8085 board: all registers are memory mapped.
 * hal_screen_wait is in ../hal_screen.c. */
#include "../hal.h"

#ifndef HAL_DIRECT_MEMORY_MAP
uint8_t hal_read(uint16_t addr)
{
    return *(volatile uint8_t *)addr;
}

void hal_poke(uint16_t addr, uint8_t value)
{
    *(volatile uint8_t *)addr = value;
}
#endif

uint32_t hal_millis(void)
{
    return 0; /* size measurements only: no time base on this target */
}

uint32_t hal_micros(void)
{
    return 0;
}

void hal_boot_loader(void)
{
    /* none: new firmware means new EPROMs */
}

/* No watchdog on the original board. */
void hal_alive(void)
{
}

uint8_t hal_restarted_after_hang(void)
{
    return 0;
}

/* No serial port on the original board. */
int16_t hal_serial_read(void)
{
    return -1;
}

uint16_t hal_serial_write(const uint8_t *data, uint16_t length)
{
    (void)data;
    return length;
}

uint16_t hal_serial_session(void)
{
    return 0;
}

void hal_debug_output(uint8_t on)
{
    (void)on;
}

void hal_delay_us(uint16_t us)
{
    /* Rough; to be measured on real hardware. */
    for (volatile uint16_t i = 0; i < us / 16u; i++)
        ;
}

void hal_delay_ms(uint16_t ms)
{
    /* About 5 ms per thousand iterations at the 5 MHz CPU clock; refine on real hardware. */
    for (volatile uint16_t i = 0; i < ms; i++)
        for (volatile uint16_t j = 0; j < 200u; j++)
            ;
}

/* No store for the frequency response table. */
void hal_store_read(uint16_t offset, uint8_t *data, uint16_t length)
{
    (void)offset;
    while (length--)
        *data++ = 0xFFu;
}

uint8_t hal_store_write(const uint8_t *data, uint16_t length)
{
    (void)data;
    (void)length;
    return 0;
}
