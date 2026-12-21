/* Text formatting and keypad entry helpers shared by the instrument screens. */
#ifndef FORMAT_H
#define FORMAT_H

#include <stdint.h>

/* Writes value with the given number of decimals; returns a pointer to the terminator. */
char *put_fixed(char *out, uint32_t value, uint8_t decimals);
char *put_text(char *out, const char *text);
/* The lowest digits of value in hex, upper case; returns a pointer to the terminator. */
char *put_hex(char *out, uint16_t value, uint8_t digits);

/* A phase deviation given in 0.0001 rad, as "1.25RAD". */
char *put_radians(char *out, uint32_t ten_thousandths);

/* An audio frequency set in 0.1 Hz: Hz below 1 kHz, then kHz with 0.1 Hz, from 3276.8 Hz on, where the settings
 * go in steps of 1 Hz, with 1 Hz. */
char *put_audio_freq(char *out, uint32_t tenths);

/* A measured audio frequency: Hz with 0.1 Hz below 1 kHz, then kHz with 1 Hz. */
char *put_measured_freq(char *out, double hz);

/* Prints text and blanks the rest of the field. */
void print_field(uint8_t col, uint8_t row, const char *text, uint8_t width);

/* The name of an AF filter in its field; wide names the 50 kHz low pass, which the transmitter tests call 15kHz LP.
 * The 300 of the 300 Hz low pass is drawn in the small digits of the character set. Returns the name in plain
 * characters. */
const char *print_filter_name(uint8_t col, uint8_t row, uint8_t width, uint8_t filter, const char *wide);

/* Converts a keypad entry to a value scaled by scale, rounded to the nearest whole step; returns
 * 0 for malformed input or a value that does not fit 32 bits. */
uint8_t parse_entry(const char *entry, uint8_t length, int32_t scale, int32_t *result);

/* The same as a plain number, for entries with more decimals than a fixed scale holds. */
uint8_t parse_entry_number(const char *entry, uint8_t length, double *result);

/* value times scale, rounded to a whole number: 0 when negative, UINT32_MAX when too large. */
uint32_t round_scaled(double value, double scale);

#endif
