#include "format.h"

#include <math.h>

#include "meter.h"
#include "screen.h"

char *put_fixed(char *out, uint32_t value, uint8_t decimals)
{
    char digits[10]; /* as many as a 32-bit value has */
    uint8_t count = 0;

    do {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);

    /* From the highest place down; places above the digits are the zeros around the point. */
    for (uint16_t place = count > decimals ? count : decimals + 1u; place-- > 0;) {
        *out++ = place < count ? digits[place] : '0';
        if (place == decimals && decimals)
            *out++ = '.';
    }
    *out = 0;
    return out;
}

char *put_text(char *out, const char *text)
{
    while (*text)
        *out++ = *text++;
    *out = 0;
    return out;
}

char *put_hex(char *out, uint16_t value, uint8_t digits)
{
    out[digits] = 0;
    for (uint8_t place = digits; place-- > 0; value >>= 4)
        out[place] = "0123456789ABCDEF"[value & 0x0Fu];
    return out + digits;
}

char *put_audio_freq(char *out, uint32_t tenths)
{
    if (tenths < 10000u)
        return put_text(put_fixed(out, tenths, 1), "Hz");
    if (tenths < 32768u)
        return put_text(put_fixed(out, tenths, 4), "kHz");
    return put_text(put_fixed(out, (tenths + 5u) / 10u, 3), "kHz");
}

char *put_measured_freq(char *out, double hz)
{
    uint32_t tenths = round_scaled(hz, 10.0);

    if (tenths < 10000u)
        return put_text(put_fixed(out, tenths, 1), "Hz");
    return put_text(put_fixed(out, round_scaled(hz, 1.0), 3), "kHz");
}

char *put_radians(char *out, uint32_t ten_thousandths)
{
    return put_text(put_fixed(out, (ten_thousandths + 50u) / 100u, 2), "RAD");
}

void print_field(uint8_t col, uint8_t row, const char *text, uint8_t width)
{
    char line[SCREEN_COLS + 1];
    uint8_t used = 0;

    /* A longer text ends at the edge: what went on in the next line, nobody would erase there. */
    while (text[used] && col + used < SCREEN_COLS) {
        line[used] = text[used];
        used++;
    }
    line[used] = 0;
    screen_print(col, row, line);
    while (used < width)
        screen_put((uint8_t)(col + used++), row, ' ');
}

const char *print_filter_name(uint8_t col, uint8_t row, uint8_t width, uint8_t filter, const char *wide)
{
    static const uint8_t small_300[] = {6, 3, 3};

    if (filter == AF_FILTER_BAND_PASS) {
        print_field(col, row, "0.3-3.4kHz", width);
        return "0.3-3.4kHz";
    }
    if (filter == AF_FILTER_LOW_PASS_50K) {
        print_field(col, row, wide, width);
        return wide;
    }
    print_field(col, row, "   Hz LP", width);
    for (uint8_t i = 0; i < sizeof small_300; i++)
        screen_put((uint8_t)(col + i), row, small_300[i]);
    return "300Hz LP";
}

/*
 * The keypad entry grammar shared by both parsers: digits, at most one decimal point and a
 * leading minus. Gives the digits as a signed whole number and how many follow the point.
 */
static uint8_t scan_entry(const char *entry, uint8_t length, double *mantissa, uint8_t *decimals)
{
    double value = 0.0;
    uint8_t in_fraction = 0;
    uint8_t negative = 0;
    uint8_t digits = 0;

    *decimals = 0;
    for (uint8_t i = 0; i < length; i++) {
        char c = entry[i];
        if (c == '-' && i == 0) {
            negative = 1;
        } else if (c == '.' && !in_fraction) {
            in_fraction = 1;
        } else if (c >= '0' && c <= '9') {
            value = value * 10.0 + (c - '0');
            if (in_fraction)
                (*decimals)++;
            digits++;
        } else {
            return 0;
        }
    }
    if (!digits)
        return 0;
    *mantissa = negative ? -value : value;
    return 1;
}

uint8_t parse_entry(const char *entry, uint8_t length, int32_t scale, int32_t *result)
{
    double mantissa;
    uint8_t decimals;
    double divisor = 1.0;

    if (!scan_entry(entry, length, &mantissa, &decimals))
        return 0;
    while (decimals--)
        divisor *= 10.0;
    /* One division by an exact power of ten, so that a half step stays a half step. More decimals
     * than the scale holds round to the nearest step, a half step away from zero. */
    double value = mantissa * scale / divisor;

    value = value < 0.0 ? -floor(-value + 0.5) : floor(value + 0.5);
    if (!(value <= INT32_MAX && value >= -INT32_MAX))
        return 0;
    *result = (int32_t)value;
    return 1;
}

uint8_t parse_entry_number(const char *entry, uint8_t length, double *result)
{
    double mantissa;
    uint8_t decimals;
    double divisor = 1.0;

    if (!scan_entry(entry, length, &mantissa, &decimals))
        return 0;
    while (decimals--)
        divisor *= 10.0;
    *result = mantissa / divisor;
    return 1;
}

uint32_t round_scaled(double value, double scale)
{
    double scaled = value * scale + 0.5;

    /* As the processor of the board converts: below zero and not a number give 0, too much the most. */
    if (!(scaled > 0.0))
        return 0;
    return scaled < 4294967296.0 ? (uint32_t)scaled : UINT32_MAX;
}
