#include "format.h"

#include "screen.h"

char *put_fixed(char *out, uint32_t value, uint8_t decimals)
{
    char digits[11];
    uint8_t count = 0;

    do {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value || count <= decimals);

    while (count--) {
        *out++ = digits[count];
        if (count == decimals && decimals)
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
    int32_t divisor = 1;

    if (!scan_entry(entry, length, &mantissa, &decimals) || decimals > 9
        || mantissa > INT32_MAX || mantissa < -INT32_MAX)
        return 0;
    while (decimals--)
        divisor *= 10;
    *result = (int32_t)mantissa * (scale / divisor);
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
    return (uint32_t)(value * scale + 0.5);
}
