/*
 * Reboots the host asks for over USB, and the one when the firmware hangs.
 *
 * The board's BOOTSEL button cannot be reached in the instrument, so new firmware comes in
 * through the RP2350 boot loader, entered over USB: `picotool load -f` sends a request to the
 * reset interface, or the host sets the serial port to 1200 baud. `picotool reboot -f` asks
 * for a restart of the firmware the same way.
 *
 * The Pico SDK handles these requests itself and reboots inside the USB interrupt. These
 * functions take its place (see CMakeLists.txt): the interrupt only notes the request, and the
 * main loop carries it out when it is between two steps, so that it can first park the RF
 * generator and leave a notice on the screen.
 */
#include "pico/bootrom.h"
#include "pico/time.h"
#include "pico/usb_reset.h"
#include "hardware/watchdog.h"
#include "tusb.h"

#include "../hal.h"
#include "board.h"

/* Longer than the main loop ever waits, a STORE of a whole settings slot included. If the
 * main loop has not acted by then, the reboot happens without it. */
#define REBOOT_GRACE_MS 2000u
#define BOOTSEL_BAUD_RATE 1200u
#define BOOTSEL_INTERFACE_MASK 0x3u /* request value bits: boot loader interfaces to leave out */

static volatile board_reboot_kind requested;
static volatile bool deferred;
static uint32_t disable_interface_mask;
static uint8_t reset_interface;

static bool after_hang;

/* The watchdog resets the chip without any help of the program. The pull-ups on the board then switch the level
 * translators off, as at power-on. */
void board_watch_for_hangs(void)
{
    after_hang = watchdog_enable_caused_reboot(); /* before watchdog_enable, which marks the next one */
    watchdog_enable(HAL_HANG_MS, true);
}

void hal_alive(void)
{
    watchdog_update();
}

uint8_t hal_restarted_after_hang(void)
{
    return after_hang;
}

void board_reboot(board_reboot_kind kind)
{
    board_stop();
    if (kind == BOARD_REBOOT_BOOT_LOADER)
        rom_reset_usb_boot_extra(-1, disable_interface_mask, false); /* the board has no LED */
    watchdog_reboot(0, 0, 0);
    for (;;)
        tight_loop_contents();
}

/* HOLD DISPLAY held while switching on (see app_power_on). */
void hal_boot_loader(void)
{
    board_reboot(BOARD_REBOOT_BOOT_LOADER);
}

static int64_t reboot_anyway(alarm_id_t id, void *data)
{
    (void)id;
    (void)data;
    board_reboot(requested);
}

/* Called inside the USB interrupt. */
static void request_reboot(board_reboot_kind kind, uint32_t interface_mask)
{
    if (requested != BOARD_REBOOT_NONE)
        return;
    disable_interface_mask = interface_mask;
    requested = kind;
    if (!deferred || add_alarm_in_ms(REBOOT_GRACE_MS, reboot_anyway, NULL, true) < 0)
        board_reboot(kind);
}

void board_defer_reboots(void)
{
    deferred = true;
}

board_reboot_kind board_reboot_requested(void)
{
    return requested;
}

/* The SDK's reset interface driver, with our handling of its requests. */
static uint16_t reset_open(uint8_t rhport, tusb_desc_interface_t const *desc, uint16_t max_len)
{
    uint16_t length = usb_reset_interface_open(rhport, desc, max_len);

    if (length)
        reset_interface = desc->bInterfaceNumber;
    return length;
}

static bool reset_control_xfer(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request)
{
    board_reboot_kind kind;

    if (stage != CONTROL_STAGE_SETUP)
        return true;
    if (request->wIndex != reset_interface)
        return false;
    if (request->bRequest == RESET_REQUEST_BOOTSEL)
        kind = BOARD_REBOOT_BOOT_LOADER;
    else if (request->bRequest == RESET_REQUEST_FLASH)
        kind = BOARD_REBOOT_FIRMWARE;
    else
        return false;
    tud_control_status(rhport, request);
    request_reboot(kind, request->wValue & BOOTSEL_INTERFACE_MASK);
    return true;
}

static const usbd_class_driver_t reset_driver = {
    .init = usb_reset_interface_init,
    .reset = usb_reset_interface_reset,
    .open = reset_open,
    .control_xfer_cb = reset_control_xfer,
    .xfer_cb = usb_reset_interface_xfer_cb,
};

usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *driver_count)
{
    *driver_count = 1;
    return &reset_driver;
}

void tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const *coding)
{
    (void)itf;
    if (coding->bit_rate == BOOTSEL_BAUD_RATE)
        request_reboot(BOARD_REBOOT_BOOT_LOADER, 0);
}
