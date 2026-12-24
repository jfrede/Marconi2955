/* Start-up, reset and interrupt lines of the board that replaces the 8085. */
#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h>
#include <stdint.h>

/* Waits for the instrument's reset, starts the bus and releases the GPIB board from reset. */
void board_start(void);

/* Ends the bus cycle in progress and switches the level translators off, before a reboot. */
void board_stop(void);

/*
 * Reboots the host asks for over USB: into the boot loader (`picotool load -f`, or the serial
 * port set to 1200 baud) or into the firmware again (`picotool reboot -f`). See reboot.c.
 */
typedef enum { BOARD_REBOOT_NONE, BOARD_REBOOT_BOOT_LOADER, BOARD_REBOOT_FIRMWARE } board_reboot_kind;

/*
 * Until this is called, a reboot happens as soon as it is asked for. After it, the main loop
 * gets it from board_reboot_requested and calls board_reboot itself, at a point where it can
 * first put the instrument into a safe state.
 */
void board_defer_reboots(void);
board_reboot_kind board_reboot_requested(void);

/* From here on the firmware starts again when it hangs, that is when hal_alive is not called for HAL_HANG_MS. */
void board_watch_for_hangs(void);

/* Stops the bus and reboots. */
void __attribute__((noreturn)) board_reboot(board_reboot_kind kind);

/* Knob steps counted since the last call: positive is clockwise. */
int32_t board_take_knob_steps(void);

/* The key-pressed latch (RST 6.5). */
bool board_key_pressed(void);

/* RST 5.5, RST 6.5, RST 7.5, SID, RESET IN and 5 MHz as bits 0-5; 0 on the Pico Plus 2. */
uint32_t board_inputs(void);

#endif
