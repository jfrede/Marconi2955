/*
 * The USB serial port for ar488.c. It shares the SDK's stdio over USB with the debug messages,
 * but passes bytes unchanged (no LF to CR LF) and never waits for the host.
 */
#include "pico/stdio.h"
#include "pico/stdio_usb.h"
#include "pico/time.h"
#include "hardware/sync.h"
#include "tusb.h"

#include "../hal.h"

#define RX_CHUNK 64

static char rx[RX_CHUNK];
static int rx_length, rx_next;
static uint16_t rx_session; /* the opening of the port the bytes in rx belong to */

/* The host opens the port by setting DTR. These callbacks run in the USB task, in an interrupt on
 * this core. */
static volatile uint16_t openings; /* never 0 once the port has been opened */
static bool dtr_set;

/* The host has set up the device, after plugging in or a bus reset: the port starts closed. */
void tud_mount_cb(void)
{
    dtr_set = false;
}

void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts)
{
    (void)itf;
    (void)rts;
    if (dtr && !dtr_set) {
        openings = openings == UINT16_MAX ? 1u : (uint16_t)(openings + 1u);
        /* Neither what the last program sent nor answers it did not fetch are for this one. */
        tud_cdc_read_flush();
        tud_cdc_write_clear();
    }
    dtr_set = dtr;
}

uint16_t hal_serial_session(void)
{
    return stdio_usb_connected() ? openings : 0u;
}

/* While the port is closed, nothing is read, and what came in is dropped (see ar488_poll). */
int16_t hal_serial_read(void)
{
    if (!stdio_usb_connected()) {
        /* stdio does not read a closed port, and TinyUSB keeps its buffer when DTR drops, so the
         * next program would get these bytes. The USB task runs in an interrupt on this core. */
        uint32_t interrupts = save_and_disable_interrupts();

        tud_cdc_read_flush();
        restore_interrupts(interrupts);
        rx_next = rx_length = 0;
        return -1;
    }
    if (rx_session != openings)
        rx_next = rx_length = 0;
    if (rx_next == rx_length) {
        rx_session = openings;
        int count = stdio_get_until(rx, sizeof rx, get_absolute_time()); /* does not wait */

        rx_next = rx_length = 0;
        if (count <= 0 || rx_session != openings)
            return -1;
        rx_length = count;
    }
    return (uint8_t)rx[rx_next++];
}

/* Only as much as the USB buffer holds, so that a host that does not read cannot stop the
 * instrument. stdio_usb itself would wait for room, and give up only after half a second. */
uint16_t hal_serial_write(const uint8_t *data, uint16_t length)
{
    uint32_t room;

    if (!stdio_usb_connected())
        return length;
    room = tud_cdc_write_available();
    if (length > room)
        length = (uint16_t)room;
    if (length)
        stdio_put_string((const char *)data, length, false, false);
    return length;
}
