/* The instrument firmware on the RP2350 that replaces the 8085. */
#include "pico/stdlib.h"

#include "../app.h"
#include "../hal.h"
#include "../keys.h"
#include "board.h"

int main(void)
{
    hal_debug_output(0); /* the serial port carries GPIB commands; DG1 switches it on */
    stdio_init_all();
    board_start();

    app_power_on();
    board_defer_reboots();
    for (;;) {
        board_reboot_kind reboot = board_reboot_requested();
        if (reboot != BOARD_REBOOT_NONE) {
            if (reboot == BOARD_REBOOT_BOOT_LOADER)
                app_firmware_update();
            board_reboot(reboot);
        }

        app_poll();

        if (board_key_pressed()) {
            uint8_t code = keys_read();
            if (code)
                app_key(code);
            keys_rearm();
        }

        for (int32_t steps = board_take_knob_steps(); steps != 0; steps += steps > 0 ? -1 : 1)
            app_knob(steps > 0 ? 1 : -1);
    }
}
