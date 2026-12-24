#include "shack.h"

#include "hal.h"
#include "meter.h"
#include "regs.h"
#include "screen.h"

#define BLOCK 0x1Fu /* reverse-field space */
#define STAR 0x12u
#define DOT_US 100000u      /* 12 words per minute */
#define HALF_PERIOD_US 625u /* 800 Hz */
#define LEAD_IN 3u         /* let the first screen reach the CRT before the call */

/* The first character goes on the CRT, the rest to the keyer.
 * The line break between the CQ and the sign-off sounds like a word space. */
static const char *const call[] = {
    "C-.-.", "Q--.-", " ", "C-.-.", "Q--.-", " ",
    "D-..", "K-.-", "3...--", "J.---", "F..-.", " ", "K-.-", "\n",
    "7--...", "3...--", " ", "D-..", "E.", " ",
    "M--", "O---", "E.", "P.--.", "P.--.", "E.", "L.-.."
};
#define LETTERS (sizeof call / sizeof call[0])

static uint32_t dot_start, frame;
static uint8_t active, letter, keyed, tone_bits;

/* One tick per dot. A space adds four dots to the three after the preceding letter. */
static void read_call(uint32_t tick)
{
    keyed = 0;
    for (letter = 0; letter < LETTERS; letter++) {
        const char *mark = call[letter] + 1;
        if (!*mark) {
            if (tick < 4)
                return;
            tick -= 4;
            continue;
        }
        while (*mark) {
            uint8_t length = *mark++ == '-' ? 3 : 1;
            uint8_t gap = *mark ? 1 : 3;

            if (tick < length + gap) {
                keyed = tick < length;
                return;
            }
            tick -= length + gap;
        }
    }
}

/* Like the overload tone, switch bit 3 of the AF filter with the band pass selected.
 * Leave the meter's own setting alone. Neither generator is involved. */
static void sidetone(uint32_t elapsed)
{
    uint8_t bits = 0;

    if (keyed)
        bits = (elapsed / HALF_PERIOD_US) % 2u ? 0x04u : 0x0Cu;
    if (bits == tone_bits)
        return;
    tone_bits = bits;
    uint8_t filter = meter_filter_register();
    if (bits)
        filter = (uint8_t)((filter & ~METER_FILTER_MASK) | bits);
    hal_write(REG_AF_FILTER, filter);
}

static void art(uint8_t col, uint8_t row, const char *line)
{
    for (; *line; line++, col++)
        screen_put(col, row, *line == '#' ? BLOCK : (uint8_t)*line);
}

static void eye(uint8_t col, uint8_t closed)
{
    static const char *const open_eye[] = {
        "  ####  ", " ##  ## ", "##    ##", "#  #   #",
        "#    . #", "##    ##", " ##  ## ", "  ####  "
    };
    static const char *const shut_eye[] = {
        "        ", "        ", "        ", "  ####  ",
        " #    # ", "        ", "        ", "        "
    };
    for (uint8_t i = 0; i < 8; i++)
        art(col, 14 + i, closed ? shut_eye[i] : open_eye[i]);
}

/* A ripple travels across the crown and down each cheek. The tips trail the
 * roots by a few ticks. The fur around the eyes stays put. */
static int8_t sway(uint32_t tick, uint8_t pace)
{
    static const int8_t offsets[] = {0, 1, 1, 0, 0, -1, -1, 0};
    return offsets[(tick / pace) % (sizeof offsets / sizeof offsets[0])];
}

static void draw_fur(void)
{
    static const char *const fur[] = {
        "       .   V    /    V  .  /  .",
        "    .    V  Y  /V . /  /  V  /   .",
        "  .  -  VX   VW  Y / VY  W  /  -  .",
        "    V  -   WY  V W Y  VY  X  /  -",
        "  -   VX Y                   WV   -",
        "    -  VW                     X V  - -",
        "  -  -  X                     W  -   .",
        "  - -  VW                     XW - -",
        "  . - X V                     V Y   -.",
        "  - -  WY                     X  - -",
        "   / V XX                    W WV   -",
        "  -  /  V X                  W V  -",
        "  . /  /W  V W  Y  V X V W  X  V  V  .",
        "   /  .  V    X VW W Y W V   V     V"
    };

    for (uint8_t row = 0; row < sizeof fur / sizeof fur[0]; row++) {
        /* Only changed cells reach the CRT, including where a tip used to be. */
        for (uint8_t x = 0; x < SCREEN_COLS; x++)
            screen_put(x, row + 10, ' ');
        for (uint8_t x = 0; fur[row][x]; x++) {
            if (fur[row][x] == ' ')
                continue;
            int8_t dx = 0;
            if (row < 3)
                dx = sway(frame + 2u * row + (39u - x) / 5u, 3);
            else if (x < 6)
                dx = sway(frame + 17u - row, 4);
            else if (x >= 34)
                dx = -sway(frame + 21u - row, 4);
            else if (row == 13)
                dx = sway(frame + x / 3u, 3);
            screen_put((uint8_t)(x + dx), row + 10, (uint8_t)fur[row][x]);
        }
    }
}

static void draw_call(void)
{
    uint8_t col = 13, row = 8;

    for (uint8_t i = 0; i < LETTERS; i++) {
        char c = call[i][0];
        if (c == '\n') {
            col = 13;
            row = 30;
            continue;
        }
        screen_put(col, row, (uint8_t)c);
        screen_put(col, row + 1, i == letter && c != ' ' ? SCREEN_CURSOR : ' ');
        col++;
    }
}

static void draw_frame(void)
{
    /* The two wave fronts either side of the call sign. */
    static const uint8_t arc[] = {3, 2, 1, 1, 1, 2, 3};
    uint8_t blink = frame % 43u >= 41u;

    for (uint8_t i = 0; i < 7; i++) {
        screen_put(arc[i], i + 1, keyed ? BLOCK : ' ');
        screen_put(39 - arc[i], i + 1, keyed ? BLOCK : ' ');
    }
    for (uint8_t i = 3; i <= 5; i++) {
        uint8_t x = i == 4 ? 3 : 4;
        screen_put(x, i, keyed ? BLOCK : ' ');
        screen_put(39 - x, i, keyed ? BLOCK : ' ');
    }
    draw_call();
    draw_fur();
    eye(11, blink);
    eye(21, blink || (frame % 86u >= 22u && frame % 86u <= 24u));
    art(8, 26, keyed ? "##" : "  ");
}

void shack_redraw(void)
{
    static const char *const sign[] = {
        "####  #   # ####     # #####",
        "#   # #  #      #    # #",
        "#   # ###    ###     # ####",
        "#   # #  #      # #  # #",
        "####  #   # ####   ##  #"
    };

    screen_clear();
    for (uint8_t i = 0; i < sizeof sign / sizeof sign[0]; i++)
        art(6, i + 2, sign[i]);
    screen_put(10, 8, STAR);
    screen_put(28, 8, STAR);
    screen_frame(2, 24, 38, 28);
    art(4, 25, " #  TX");
    art(4, 26, "#/#");
    art(4, 27, " #");
    screen_print_reverse(12, 26, "14.060");
    screen_print(18, 26, "MHz CW  12 WPM");
    art(34, 25, " #");
    art(34, 26, "#/#");
    art(34, 27, " #");
    screen_print(1, 30, "REP: PLAY");
    screen_put(11, 30, STAR);
    screen_put(27, 30, STAR);
    screen_print(29, 30, "HOLD: BACK");
    draw_frame();
}

void shack_start(void)
{
    active = 1;
    frame = 0;
    letter = LETTERS;
    dot_start = hal_micros();
    shack_redraw();
}

void shack_poll(void)
{
    if (!active)
        return;
    uint32_t now = hal_micros();
    uint32_t elapsed = now - dot_start;

    if (elapsed >= DOT_US) {
        frame += elapsed / DOT_US;
        elapsed %= DOT_US;
        dot_start = now - elapsed;
        if (frame >= LEAD_IN)
            read_call(frame - LEAD_IN);
        draw_frame();
    }
    sidetone(elapsed);
}

void shack_stop(void)
{
    active = keyed = 0;
    sidetone(0);
    frame = 0;
    letter = LETTERS;
}
