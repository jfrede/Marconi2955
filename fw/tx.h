/* Transmitter test screen. */
#ifndef TX_H
#define TX_H

#include <stdint.h>

#include "settings.h"

void tx_init(void);

/* Switches the hardware to transmitter measurement and draws the screen. */
void tx_enter(void);

/* Restores what tx_enter changed; the caller redraws its own screen. */
void tx_leave(void);

/* Redraws the transmitter test after another page has been on the screen. */
/* AUDIO TEST: the AF generator on the audio test screen. */
void tx_audio_begin(void);
void tx_audio_end(void);
void tx_audio_draw(void);
uint8_t tx_audio_key(uint8_t code);

void tx_format_af_freq_inc(char *out);
void tx_format_af_level_inc(char *out);

uint8_t tx_two_tone(void);
void tx_set_two_tone(uint8_t on);
void tx_resume(void);

/* After the screen was rebuilt during HOLD: shows the frozen readings again. */
void tx_draw_held_readings(void);

void tx_poll(uint8_t update_display);

/* Redraws the fields, for example after a prompt has covered them. */
void tx_refresh(void);

/* Handles one step of the VARIABLE control. */
void tx_knob(int32_t steps); /* the sum of the steps since the last pass, negative for down */

/* Returns 1 if the key was used. */
uint8_t tx_key(uint8_t code);
/* The AM key from the front panel: AM, then USB, LSB and AM again (not in the original). */
void tx_am_key_again(void);

/* The attenuator accessory after AF GEN OUTPUT, 0 (none) to TX_AF_ATTENUATOR_MAX in 0.1 dB.
 * AF levels are shown and entered as they leave it. 30 dB already makes small levels fine
 * enough; more would only cut the top of the range. */
#define TX_AF_ATTENUATOR_MAX 300
int16_t tx_af_attenuator(void);
void tx_store_af_attenuator(int16_t tenths_db);

/* Makes the AF generator settings readable over GPIB while the receiver test is shown. */
void tx_publish_settings(void);

uint8_t tx_manual(void);
/* The transmitter's frequency in 10 Hz, typed or measured, or 0. Known after the test is left, too. */
int32_t tx_frequency(void);
/* As if this frequency had been typed. */
void tx_set_frequency(int32_t tens_of_hz);
uint8_t tx_filter(void);
uint8_t tx_distortion_on(void);
/* The RF socket, 1 for N. The receiver test and this one share the choice: the caller sets it before
 * tx_enter and takes it back when it leaves. */
uint8_t tx_input_select(void);
void tx_set_input_select(uint8_t n_socket);
uint8_t tx_mod_kind(void);  /* the demodulated kind: 1 AM, 2 FM, 3 PM */

/* Copies the transmitter test settings to or from a stored settings record. */
void tx_get_settings(instrument_settings *s);
void tx_set_settings(const instrument_settings *s);

/* The self test measures with the DUPLEX cycle, without its screen. */
void tx_selftest_begin(void);
void tx_selftest_end(void);
/* Tunes the receiver to the generator and starts a new count, once the generator is set. */
void tx_selftest_measure(double hz);
/* Drops the RF counter's reading and starts a new count. tx_measured_hz() is 0 until it ends. */
void tx_selftest_count(void);
void tx_selftest_demod(uint8_t kind);
double tx_selftest_power_mw(void);
double tx_selftest_mod_level(void);

/* DUPLEX: the transmitter half of the screen and the shared measurement cycle.
 * The transmitter is measured with the generator's modulation kind: 1 AM, 2 FM, 3 PM. */
void tx_duplex_begin(uint8_t mod_kind);
void tx_duplex_end(void);
void tx_duplex_set_one_port(uint8_t one_port);
/* Returns 1 when new receiver readings are ready to be drawn. */
uint8_t tx_duplex_poll(uint8_t update_display);
void tx_duplex_draw_held_readings(void);
void tx_duplex_draw(uint8_t one_port, uint8_t filter, uint8_t af_selected, uint8_t freq_selected, uint8_t field,
                    const char *entry, uint8_t entry_len);
/* A typed transmitter frequency, scale the unit of the entry in 10 Hz; returns 0 if the receiver cannot tune to it. */
uint8_t tx_set_manual_frequency(const char *entry, uint8_t entry_len, int32_t scale, const char *unit);
uint8_t tx_duplex_set_af_level(const char *entry, uint8_t entry_len, uint8_t unit_key);
void tx_duplex_set_modulation(uint8_t mod_kind);
/* A recalled generator level in 0.1 mV; a damaged one gives the start level of 10 mV. */
void tx_duplex_set_af_level_value(int32_t tenths_mv);
int32_t tx_duplex_af_level(void);
uint8_t tx_duplex_knob_af_level(int32_t steps);
double tx_measured_hz(void);

#endif
