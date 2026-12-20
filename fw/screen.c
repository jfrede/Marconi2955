#include "screen.h"

#include "hal.h"
#include "regs.h"

#define REVERSE_POINT 1u

/* The character generator has lower case only for a few unit symbols. */
static uint8_t to_screen_code(char c)
{
    switch (c) {
    case 'u': return 36;
    case 'z': return 34;
    case 'm': return 39;
    case 'd': return 40;
    case 'k': return 41;
    default: return (uint8_t)c;
    }
}

#define SCREEN_CELLS (SCREEN_COLS * SCREEN_ROWS)
#define UNKNOWN 0x100u /* what is in the screen memory is not known: it cannot be read back */
#define FLUSH_STEP_US 500u /* short against the 1 ms between two looks at the counters while TONES decodes */

/*
 * The screen memory cannot be read back and takes a character every 64 us. Drawing goes to a copy
 * (wanted), and the flush sends the cells that differ from what was sent last. What is erased and
 * written again within one pass of the main loop thus never reaches the screen.
 */
static uint8_t wanted[SCREEN_CELLS];
static uint16_t sent[SCREEN_CELLS];
static uint16_t scan;    /* where the next flush goes on */
static uint8_t pending;  /* wanted and sent may differ */
static uint8_t ready;
static uint8_t output_off;

/* What the screen memory holds is not known: after power-on, or once another writer has used it. */
static void invalidate(void)
{
    for (uint16_t i = 0; i < SCREEN_CELLS; i++)
        sent[i] = UNKNOWN;
    scan = 0;
    pending = 1;
}

void screen_reset(void)
{
    for (uint16_t i = 0; i < SCREEN_CELLS; i++)
        wanted[i] = ' ';
    invalidate();
    ready = 1;
}

void screen_register_written(uint16_t address)
{
    if (address >= REG_SCREEN_CHAR && address <= REG_SCREEN_ROW)
        invalidate();
}

static void flush(uint32_t budget_us)
{
    uint32_t start;

    if (!pending)
        return;
    start = hal_micros();
    for (uint16_t n = 0; n < SCREEN_CELLS; n++) {
        uint16_t cell = scan;

        scan = (uint16_t)(scan + 1u == SCREEN_CELLS ? 0u : scan + 1u);
        if (sent[cell] == wanted[cell])
            continue;
        hal_screen_wait();
        hal_write(REG_SCREEN_ROW, (uint8_t)(cell / SCREEN_COLS));
        hal_write(REG_SCREEN_COL, (uint8_t)(cell % SCREEN_COLS));
        hal_write(REG_SCREEN_CHAR, wanted[cell]);
        hal_screen_done();
        sent[cell] = wanted[cell];
        if (budget_us && (uint32_t)(hal_micros() - start) >= budget_us)
            return; /* goes on with the next call, which looks at every cell again */
    }
    pending = 0;
}

void screen_flush(void)
{
    flush(FLUSH_STEP_US);
}

void screen_flush_all(void)
{
    flush(0);
}

void screen_set_output(uint8_t on)
{
    if (!on && !output_off)
        screen_flush_all(); /* what is drawn while it is off is lost */
    output_off = !on;
}

uint8_t screen_output(void)
{
    return !output_off;
}

void screen_put(uint8_t col, uint8_t row, uint8_t code)
{
    if (output_off || col >= SCREEN_COLS || row >= SCREEN_ROWS)
        return;
    if (!ready)
        screen_reset();
    uint16_t cell = (uint16_t)(row * SCREEN_COLS + col);

    wanted[cell] = code;
    if (sent[cell] != code)
        pending = 1;
}

void screen_clear(void)
{
    if (output_off)
        return;
    screen_reset(); /* the memory may have been written to from outside, so all of it is sent again */
}

/* Reverse-field letters follow the alphabet; the digits are scattered in the character set. */
#define REVERSE_MINUS 0u

static uint8_t reverse_code(char c)
{
    static const uint8_t digits[10] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

    if (c >= 'A' && c <= 'Z')
        return (uint8_t)(c + 32);
    if (c >= '0' && c <= '9')
        return digits[c - '0'];
    if (c == '-')
        return REVERSE_MINUS;
    return c == '.' ? REVERSE_POINT : (uint8_t)c;
}

#define SOFTKEY_ROWS_PER_KEY 4u
#define SOFTKEY_TIP_COL 38u
#define BOX_TOP_LEFT 0x3Cu
#define BOX_SIDE 0x3Fu
#define BOX_BOTTOM_LEFT 0x3Eu
#define BOX_HORIZONTAL 0x40u
#define BOX_TOP_RIGHT 0x5Bu
#define BOX_TIP 0x5Du
#define BOX_BOTTOM_RIGHT 0x5Cu

void screen_frame(uint8_t left, uint8_t top, uint8_t right, uint8_t bottom)
{
    screen_put(left, top, BOX_TOP_LEFT);
    screen_put(left, bottom, BOX_BOTTOM_LEFT);
    for (uint8_t col = (uint8_t)(left + 1u); col < right; col++) {
        screen_put(col, top, BOX_HORIZONTAL);
        screen_put(col, bottom, BOX_HORIZONTAL);
    }
    for (uint8_t row = (uint8_t)(top + 1u); row < bottom; row++)
        screen_put(left, row, BOX_SIDE);
    for (uint8_t row = top; row <= bottom; row++)
        screen_put(right, row, BOX_SIDE);
}

void screen_print_reverse(uint8_t col, uint8_t row, const char *text)
{
    for (; *text; text++, col++) {
        char c = *text;
        /* Character codes 97-122 are the reverse-field letters. */
        screen_put(col, row, reverse_code(c));
        screen_put(col, (uint8_t)(row - 1), SCREEN_REVERSE_TOP);
    }
}

void screen_print(uint8_t col, uint8_t row, const char *text)
{
    for (; *text; text++) {
        screen_put(col, row, to_screen_code(*text));
        if (++col == SCREEN_COLS) {
            col = 0;
            row++;
        }
    }
}

void screen_softkey_box(uint8_t position, uint8_t width)
{
    uint8_t top = (uint8_t)(position * SOFTKEY_ROWS_PER_KEY);
    uint8_t left = (uint8_t)(SOFTKEY_TIP_COL - width - 1u);

    screen_put(left, top, BOX_TOP_LEFT);
    screen_put(left, (uint8_t)(top + 1u), BOX_SIDE);
    screen_put(left, (uint8_t)(top + 2u), BOX_BOTTOM_LEFT);
    for (uint8_t col = (uint8_t)(left + 1u); col < SOFTKEY_TIP_COL; col++) {
        screen_put(col, top, BOX_HORIZONTAL);
        screen_put(col, (uint8_t)(top + 2u), BOX_HORIZONTAL);
    }
    screen_put(SOFTKEY_TIP_COL, top, BOX_TOP_RIGHT);
    screen_put(SOFTKEY_TIP_COL + 1u, (uint8_t)(top + 1u), BOX_TIP);
    screen_put(SOFTKEY_TIP_COL, (uint8_t)(top + 2u), BOX_BOTTOM_RIGHT);
}
