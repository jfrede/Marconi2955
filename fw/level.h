/* RF output level control. */
#ifndef LEVEL_H
#define LEVEL_H

#include <stdint.h>

/*
 * Sets the attenuators and the fine level DAC from the EEPROM calibration.
 * tenths_dbm is the level in 0.1 dBm; bnc is non-zero for the BNC socket.
 */
/* The loss in 0.1 dB between the instrument's own circuits and the connected equipment:
 * the internal pad of the socket plus an external attenuator, if one is set.
 * Both the RF generator level and the power meter use this value. What the pad of the N socket really
 * takes off, if that is calibrated, only corrects the generator (level.c). */
int16_t level_socket_loss(uint8_t bnc);

/* An external attenuator is 0 to 40 dB in 0.1 dB; 0 means none. It stays in the EEPROM. */
#define LEVEL_EXTERNAL_MAX 400
int16_t level_external_attenuator(uint8_t bnc);
uint8_t level_external_valid(int16_t tenths_db);
void level_store_external_attenuator(uint8_t bnc, int16_t tenths_db);
void level_load_external_attenuators(void);

/* The transmitter and audio tests park the generator at 100 dB of attenuation, whichever socket
 * the switch selects; bnc sets the socket switch. */
void level_set_parked(uint8_t bnc);

void level_set(int16_t tenths_dbm, uint8_t bnc);

/* The self test: attenuation in 0.1 dB, with the output routed to the measuring circuits. */
void level_set_self_test(int16_t attenuation);

/* DUPLEX, one port: the generator output through the path to the shared N socket. */
void level_set_one_port(int16_t tenths_dbm);

/* The most attenuation, on the socket selected now: the generator has no off switch.
 * The socket stays, since it also decides where a transmitter's power goes. */
void level_set_lowest(void);

/*
 * The frequency response correction (response.c) acts on level_set, level_set_one_port and
 * level_set_self_test, with the generator's frequency. synth.c reports each new frequency; the level
 * is set again when its correction changes. level_correction_changed does the same after a change of
 * the table.
 */
void level_set_frequency(int32_t freq_10hz);
void level_correction_changed(void);

/* At power-on only, before the first level: all pads in and the fine DAC at zero, after the pads
 * have been out for a moment. */
void level_init(void);

/* The next level change is a typed value: it takes its own 10 dB step, without hysteresis. */
void level_entered(void);

/* Position within the current 10 dB step, in 0.1 dB, for the AM tracking table. */
uint8_t level_step_position(void);

/* Sets the low nibble of the shared level DAC register (modulation output mode). */
void level_set_output_mode(uint8_t mode);

/* The attenuator register also holds two things of the AF generator: the range of its count, and the
 * strobe that takes a word over into its PLL. Neither moves the RF level or the sockets. */
#define LEVEL_AF_RANGE_TENTHS 3u /* 0.1 Hz per count */
#define LEVEL_AF_RANGE_HERTZ 2u  /* 1 Hz per count, up to 10 kHz */
#define LEVEL_AF_RANGE_HIGH 0u   /* 1 Hz per count, above 10 kHz */
void level_set_af_range(uint8_t range);
void level_strobe_af_pll(void);

/* While the transmitter power is measured its range drives bit 3 of the attenuator register. */
void level_set_power_range_bit(uint8_t on);

#endif
