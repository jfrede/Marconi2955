/* Instrument application: settings, keyboard entry and screens. */
#ifndef APP_H
#define APP_H

#include <stdint.h>

#include "settings.h"

void app_init(void);
void app_redraw(void);

/* At power-on: keeps the settings of the last session for RECALL 00, then starts afresh. */
void app_power_on(void);

/* Before the firmware stops or starts again: the RF generator to its lowest level, modulation and
 * AF generator off. Nothing after this may expect the instrument to carry on. */
void app_silence(void);

/* Before the processor stops for a firmware update: app_silence, and a notice on the screen, which
 * keeps it while no processor runs. */
void app_firmware_update(void);

/* Restores the screen of the current mode, after HELP or TONES. */
void app_restore_screen(void);

/* HELP (with what it opens, such as the self test) or TONES covers the screen. */
uint8_t app_menu_open(void);

/*
 * The GPIB command RS and the end of the overload warning: the whole screen again, whatever has
 * been drawn over it, and back to measuring. HOLD, a half-typed entry, a STORE or RECALL prompt and
 * a sensitivity search end; an open HELP or TONES menu is drawn again instead. With settings (not
 * NULL) the instrument takes them over, or, while a menu is open, when it closes.
 */
void app_return_to_measuring(const instrument_settings *settings);

/* Which input the overload warning most likely means. */
typedef enum { OVERLOAD_INPUT_N, OVERLOAD_INPUT_BNC, OVERLOAD_INPUT_EITHER } overload_input;
overload_input app_overload_input(void);

/* The tones screens drive the modulation source through these. */
void app_tone_output(uint32_t tenths_hz);   /* 0 is a silent pause */
void app_tone_output_end(void);
void app_format_tone_mod(char *out);
uint8_t app_two_tone(void);
void app_two_tone_toggle(void);
uint8_t app_sat_on(void);
uint8_t app_sat_is_am(void);
uint8_t app_sat_is_pm(void);
uint32_t app_sat_freq(void);
uint32_t app_sat_level(void);
/* Both refuse a value out of range and return 0: 20 Hz to 20 kHz; up to 99 % with AM, else
 * SAT_LEVEL_MAX. */
uint8_t app_sat_set_freq(uint32_t tenths);
uint8_t app_sat_set_level(uint32_t value);
void app_sat_toggle(void);

/* The self test borrows the generator and the measuring circuits from the current mode. */
void app_selftest_begin(void);
void app_selftest_end(void);

/* The text of an increment for its GPIB reading; empty if it is not set. */
void app_format_increment(uint8_t reading, char *out);

/* Marks an external attenuator on the given socket, or clears the mark if there is none. */
void app_draw_external_attenuator(uint8_t col, uint8_t row, uint8_t bnc);

/* Runs the measurements and refreshes the readings; call it from the main loop. */
void app_poll(void);

/* Handles one key press; code = row * 8 + column + 1 as returned by keys_scan(). */
void app_key(uint8_t code);

/* Handles one step of the VARIABLE control; direction is +1 or -1. */
void app_knob(int8_t direction);

/* Several steps at once, as they came in during one pass of the main loop; the sum, negative for
 * the other direction. The result is that of single steps, but the hardware is set and the screen
 * drawn once. */
void app_knob_steps(int32_t steps);

/* State queries for the GPIB commands that act only if something has to change. */
/* A key from the GPIB interface, which works in the remote state too. */
void app_command_key(uint8_t code);

/* The complete settings, for the SV command. */
void app_get_settings(instrument_settings *settings);
void app_set_settings(const instrument_settings *settings);

/* Call after the PD/EMF setting has changed. */
void app_level_type_changed(void);

uint8_t app_is_transmit(void);
uint8_t app_tx_manual(void);
uint8_t app_ac_coupled(void);
uint8_t app_filter(void);
uint8_t app_held(void);
uint8_t app_mod_off(void);
uint8_t app_sinad_mode(void);      /* 0 off, 1 SINAD, 2 S/N */
uint8_t app_distortion_on(void);

/* Starts the sensitivity search (sensitivity.h) for the SINAD or S/N on the screen, else for a SINAD. The
 * target is in 0.1 dB. Returns 0 where there is no search: outside the receiver test's screen, during HOLD
 * and with an overload. */
uint8_t app_search_sensitivity(int32_t target);
uint8_t app_input_select(void);    /* 0 BNC, 1 N type; in DUPLEX 0 two port, 1 one port */
uint8_t app_is_duplex(void);

#endif
