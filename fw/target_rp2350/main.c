/* The instrument firmware on the RP2350 that replaces the 8085. */
#include "pico/stdlib.h"

#include "../app.h"
#include "../hal.h"
#include "../keys.h"
#include "../screen.h"
#include "board.h"

int main(void)
{
    hal_debug_output(0); /* the serial port carries GPIB commands; DG1 switches it on */
    stdio_init_all();
    board_start();

    board_watch_for_hangs();
    app_power_on();
    board_defer_reboots();
    for (;;) {
        hal_alive();

        board_reboot_kind reboot = board_reboot_requested();
        if (reboot != BOARD_REBOOT_NONE) {
            if (reboot == BOARD_REBOOT_BOOT_LOADER)
                app_firmware_update();
            else
                app_silence();
            screen_flush_all();
            board_reboot(reboot);
        }

        app_poll();

        uint8_t code = keys_poll(board_key_pressed());
        if (code)
            app_key(code);

        /* All the steps since the last pass at once: one setting of the hardware, one drawing. */
        int32_t steps = board_take_knob_steps();
        if (steps)
            app_knob_steps(steps);

        screen_flush(); /* a part of the changes each pass, so that a new screen does not hold up the rest */
    }
}
