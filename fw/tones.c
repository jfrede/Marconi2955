#include "tones.h"

#include "afcounter.h"
#include "app.h"
#include "format.h"
#include "hal.h"
#include "keys.h"
#include "modulation.h"
#include "params.h"
#include "screen.h"

/* The mode keys beside the screen, from the top. */
#define POS_0 0u
#define POS_1 1u
#define POS_2 2u
#define POS_3 3u
#define POS_4 4u
#define POS_5 5u
#define POS_6 6u
#define POS_7 7u
#define ROW_PER_KEY 4u

#define SK_0 KEY_TX
#define SK_1 KEY_RX
#define SK_2 KEY_DUPLEX
#define SK_3 KEY_TONES
#define SK_4 KEY_BAR_CHART
#define SK_5 KEY_SCOPE
#define SK_6 KEY_HOLD_DISPLAY
#define SK_7 KEY_HELP

#define KEY_MILLISECONDS KEY_BAR_CHART

#define STANDARD_COUNT 4u
#define USER_STANDARD STANDARD_COUNT
#define TONE_NUMBERS 15u
#define SENT_TONES_MAX 11u
#define RECEIVED_TONES_MAX 12u
#define TONE_EMPTY (-2)
#define TONE_NULL (-1)
#define TONE_ENTRY_SIZE 3u
#define ENTRY_SIZE 12u
#define EXTENDED_FROM_LAST 5u  /* the tone extended is the fifth from the last */
#define EXTEND_FACTOR 10u
#define EXTEND_LIMIT_MS 700u
#define GAP_TONES 2u           /* pause between repeats, in tone durations */
#define SHIFT_MAX 9

#define USER_FREQ_ADDRESS 0xF6E0u /* 15 words: 0.1 Hz, or bit 15 and Hz above 3276.7 Hz */
#define USER_DURATION_ADDRESS 0xF6FEu /* 0.1 ms */
#define USER_FREQ_HZ_FLAG 0x8000u
#define USER_FREQ_TENTHS_LIMIT 32768u
#define USER_MIN 200u          /* 20 Hz in 0.1 Hz */
#define USER_MAX 200000u       /* 20 kHz */
#define USER_DURATION_MIN_MS 10u
#define USER_DURATION_MAX_MS 999u

#define SAT_LABEL_PM "*M  LEVEL:" /* the character set has a phi at the position of the asterisk */

/* Decoder limits, from the instrument's specification. */
#define DECODE_MIN_HZ 280.0
#define DECODE_MAX_HZ 3600.0
#define DECODE_TOLERANCE 0.025
#define DECODE_TOLERANCE_SETTLED 0.01 /* settled single periods; DZVEI 13 and 14 are 1.8 % apart */
#define DECODE_MIN_TONE_MS 10u
#define DECODE_MIN_PAUSE_MS 25u
#define DECODE_END_PAUSE_MS 800u
#define DECODE_TRIM_FROM_SAMPLES 3u /* from this many samples on, the lowest and the highest do not count */
#define DECODE_MIX_MARGIN 0.005     /* clean samples of a tone are closer; a mix lies between two tones */
#define DECODE_SINGLES_MAX 6u       /* single samples between two sure tones; more are noise */
#define DECODE_MAX_COUNT_MS 12u     /* ten periods at 900 Hz, the longest count of a tone */
#define DECODE_DROP_ERROR 1.0       /* percent: a single sample further off the standard is rather a wrong count */
#define DECODE_SINGLE_TONE_MAX_HZ 1600.0 /* a tone of 25 ms above gives three clean samples or more */
#define DECODE_SUSPECTS 1u          /* samples in range after a pause that may cover a part of ten periods */
#define DECODE_POLL_US 1000u /* between two looks at the counter: short against the shortest tone */
#define MATCH_LIMIT_PERCENT 5.0
#define ERROR_WARN_PERCENT 2.0

#define FREQ_TENTHS_KHZ_FROM 10000u   /* 1 kHz, in 0.1 Hz */
#define FREQ_TENTHS_3_DECIMALS 100000u

typedef enum {
    VIEW_CLOSED,
    VIEW_MENU,
    VIEW_SAT,
    VIEW_TWO_TONE,
    VIEW_SEND,
    VIEW_RECEIVE,
    VIEW_USER,
} tones_view;

typedef enum { ENTRY_NONE, ENTRY_SAT_FREQ, ENTRY_SAT_LEVEL, ENTRY_TONE_NUMBER, ENTRY_SHIFT, ENTRY_USER_FREQ, ENTRY_DURATION } entry_kind;

typedef enum { SEND_IDLE, SEND_BURST, SEND_CONTINUOUS, SEND_STEP } send_mode;

typedef enum { DECODE_READY, DECODE_ACTIVE, DECODE_DONE } decode_state;

typedef struct {
    const char *name;
    uint16_t duration_ms;
    uint16_t tones[TONE_NUMBERS]; /* 0.1 Hz */
} tone_standard;

/* The published tables of the calling tone standards. */
static const tone_standard standards[STANDARD_COUNT] = {
    {"CCIR", 100, {19810, 11246, 11970, 12750, 13580, 14460, 15400, 16400, 17470, 18600, 24000, 9300, 22470, 9910, 21100}},
    {"ZVEI", 70, {24000, 10606, 11600, 12700, 14000, 15300, 16700, 18300, 20000, 22000, 28000, 8100, 9700, 8850, 26000}},
    {"DZVEI", 70, {22000, 9700, 10606, 11600, 12700, 14000, 15300, 16700, 18300, 20000, 24000, 26000, 8850, 8250, 8100}},
    {"EEA", 40, {19810, 11240, 11970, 12750, 13580, 14460, 15400, 16400, 17470, 18600, 10550, 9300, 22470, 9910, 21100}},
};

typedef struct {
    double hz;
    uint32_t ms;
    uint8_t pause;
} received_tone;

static struct {
    tones_view view;
    uint8_t transmit;
    uint8_t standard;
    entry_kind entry_kind;
    char entry[ENTRY_SIZE];
    uint8_t entry_len;
    int8_t list[SENT_TONES_MAX];
    uint8_t count, cursor;
    int8_t shift;
    uint8_t extended;
    uint8_t user_cursor;
    /* sending */
    send_mode mode;
    int8_t position;
    uint32_t change_at;
    /* receiving */
    decode_state decode;
    received_tone received[RECEIVED_TONES_MAX];
    uint8_t received_count;
    double run_sum, run_min, run_max, run_first, run_newest; /* samples close to their mean */
    uint32_t run_samples; /* without the newest; 16 bits would run over after a tone of about 65 s */
    uint32_t run_start, silent_since, polled_at;
    double singles[DECODE_SINGLES_MAX + 1u]; /* runs of one sample since the last sure tone */
    uint8_t single_count, single_suspects; /* the first of them that may be parts of ten periods */
    double single_part[DECODE_SINGLES_MAX + 1u]; /* a sample above the range right before, 0 for none */
    double single_part_after[DECODE_SINGLES_MAX + 1u]; /* and right after */
    uint8_t single_joins[DECODE_SINGLES_MAX + 1u]; /* the single sample before came right before */
    double part_hz, run_part, run_part_after; /* the last sample if above the range; those around the run */
    uint8_t run_joins, single_just_added; /* the run started right after a single sample; one was added now */
    double left_hz; /* the last sure tone, 0 for a pause */
    uint32_t good_at; /* the last sample in range */
    uint32_t sampled_at; /* the last sample */
    uint8_t signal_present, run_valid, run_suspect, run_tens, out_of_range, suspect_next, adjacent, last_tens;
    uint8_t stale_next; /* silent, and the counter has not run over since its last edge */
    uint8_t report_numbers; /* GPIB reads tone numbers and errors rather than frequencies */
} t;

/* ---- values ------------------------------------------------------------------------------ */

static uint32_t user_tenths(uint8_t index)
{
    uint16_t word = param_get_word((uint16_t)(USER_FREQ_ADDRESS + index * 2u));

    return (word & USER_FREQ_HZ_FLAG) ? (uint32_t)(word & ~USER_FREQ_HZ_FLAG) * 10u : word;
}

static uint32_t standard_tenths(uint8_t number)
{
    return t.standard == USER_STANDARD ? user_tenths(number) : standards[t.standard].tones[number];
}

static uint32_t shifted_tenths(uint8_t number)
{
    int32_t base = (int32_t)standard_tenths(number);

    return (uint32_t)(base + (base * t.shift + (t.shift < 0 ? -50 : 50)) / 100);
}

static uint16_t base_duration_ms(void)
{
    if (t.standard == USER_STANDARD) {
        return (uint16_t)(param_get_word(USER_DURATION_ADDRESS) / 10u);
    }
    return standards[t.standard].duration_ms;
}

static uint16_t tone_duration_ms(uint8_t index)
{
    uint16_t ms = base_duration_ms();

    if (t.extended && index + EXTENDED_FROM_LAST == t.count) {
        uint32_t longer = (uint32_t)ms * EXTEND_FACTOR;

        if (t.standard != USER_STANDARD && longer > EXTEND_LIMIT_MS)
            longer = EXTEND_LIMIT_MS;
        return (uint16_t)longer;
    }
    return ms;
}

static const char *standard_name(void)
{
    return t.standard == USER_STANDARD ? "USER DEFINED" : standards[t.standard].name;
}

const char *tones_standard_name(void)
{
    return standard_name();
}

static void format_frequency(char *out, uint32_t tenths)
{
    if (tenths < FREQ_TENTHS_KHZ_FROM)
        put_text(put_fixed(out, tenths, 1), "Hz");
    else if (tenths < FREQ_TENTHS_3_DECIMALS)
        put_text(put_fixed(out, tenths, 4), "kHz");
    else
        put_text(put_fixed(out, tenths / 10u, 3), "kHz");
}

static void format_mod_level(char *out, uint32_t tenths)
{
    if (tenths < FREQ_TENTHS_KHZ_FROM)
        put_text(put_fixed(out, tenths / 10u, 0), "Hz");
    else
        put_text(put_fixed(out, tenths / 10u, 3), "kHz");
}

/* ---- screen helpers ----------------------------------------------------------------------- */

static void box(uint8_t position, uint8_t width, const char *text)
{
    screen_softkey_box(position, width);
    screen_print((uint8_t)(SCREEN_COLS - 2u - width), (uint8_t)(position * ROW_PER_KEY + 1u), text);
}

static void title(uint8_t col, const char *text)
{
    uint8_t length = 0;

    while (text[length])
        length++;
    screen_print(col, 0, text);
    for (uint8_t i = 0; i < length; i++)
        screen_put((uint8_t)(col + i), 1, SCREEN_UNDERLINE);
}

static void blank(uint8_t col, uint8_t row, uint8_t width)
{
    for (uint8_t i = 0; i < width; i++)
        screen_put((uint8_t)(col + i), row, ' ');
}

static void show_entry(uint8_t col, uint8_t row, uint8_t width)
{
    t.entry[t.entry_len] = 0;
    print_field(col, row, t.entry, width);
    blank(col, (uint8_t)(row + 1u), width);
    screen_put((uint8_t)(col + t.entry_len), (uint8_t)(row + 1u), SCREEN_CURSOR);
}

static void start_entry(entry_kind kind)
{
    t.entry_kind = kind;
    t.entry_len = 0;
    t.entry[0] = 0;
}

static int8_t entry_char(uint8_t code)
{
    int8_t digit = keys_digit(code);

    if (digit >= 0)
        return (int8_t)('0' + digit);
    if (code == KEY_POINT)
        return '.';
    return code == KEY_MINUS ? '-' : 0;
}

/* ---- the sequencer ------------------------------------------------------------------------ */

static void output_position(void)
{
    int8_t tone = t.list[t.position];

    app_tone_output(tone >= 0 ? shifted_tenths((uint8_t)tone) : 0u);
}

static void stop_sending(void)
{
    if (t.mode == SEND_IDLE)
        return;
    t.mode = SEND_IDLE;
    app_tone_output_end();
}

static void start_sending(send_mode mode)
{
    if (!t.count)
        return;
    t.mode = mode;
    t.position = 0;
    output_position();
    t.change_at = hal_millis() + tone_duration_ms(0);
}

static void step_tone(void)
{
    if (t.mode != SEND_STEP) {
        stop_sending();
        start_sending(SEND_STEP);
        return;
    }
    if ((uint8_t)(t.position + 1) >= t.count) {
        stop_sending();
        return;
    }
    t.position++;
    output_position();
}

static void sequencer_poll(void)
{
    if (t.mode != SEND_BURST && t.mode != SEND_CONTINUOUS)
        return;
    if ((int32_t)(hal_millis() - t.change_at) < 0)
        return;

    if (t.position < 0) {
        /* The gap before a repeat is over. */
        t.position = 0;
    } else if ((uint8_t)(t.position + 1) < t.count) {
        t.position++;
    } else if (t.mode == SEND_CONTINUOUS) {
        t.position = -1;
        app_tone_output(0);
        t.change_at += (uint32_t)base_duration_ms() * GAP_TONES;
        return;
    } else {
        stop_sending();
        return;
    }
    output_position();
    t.change_at += tone_duration_ms((uint8_t)t.position);
}

/* ---- the decoder -------------------------------------------------------------------------- */

static void add_received(double hz, uint32_t ms, uint8_t pause)
{
    if (t.received_count >= RECEIVED_TONES_MAX)
        return;
    t.received[t.received_count].hz = hz;
    t.received[t.received_count].ms = ms;
    t.received[t.received_count].pause = pause;
    t.received_count++;
}

/* The nearest tone number of the standard, and how far off it is in percent. */
static int8_t match_tone(double hz, double *error_percent)
{
    double best_size = 1000.0;
    int8_t best = -1;

    *error_percent = 0.0;
    for (uint8_t n = 0; n < TONE_NUMBERS; n++) {
        double reference = standard_tenths(n) / 10.0;
        double error = (hz - reference) / reference * 100.0;
        double size = error < 0.0 ? -error : error;

        if (size < best_size) {
            best_size = size;
            *error_percent = error;
            best = (int8_t)n;
        }
    }
    return best;
}

/* The decoder takes the samples of the audio counter. Above about 900 Hz the counter measures ten periods,
 * so that a tone of 25 ms, the shortest the instrument decodes, has only two or three samples. One of them
 * mostly reaches over the step from the tone before, and after a pause the first is a part of ten periods
 * only (docs/deviations.md). Samples close to each other make a run; a run of two or more is a sure tone.
 * A run of one sample is held back until the next sure tone or pause shows what it was: a mix lies between
 * the tones on both sides of it, and there is at most one mix between two tones. Out of the decoder's range
 * one sample alone is ignored; two in a row, or a counter without edges, are a pause. */

static uint8_t within(double a, double b, double tolerance)
{
    double difference = a > b ? a - b : b - a;

    return difference <= a * tolerance;
}

static uint8_t same_tone(double a, double b)
{
    return within(a, b, DECODE_TOLERANCE);
}

static uint8_t between(double hz, double a, double b)
{
    double low = a < b ? a : b, high = a < b ? b : a;

    return hz >= low * (1.0 - DECODE_MIX_MARGIN) && hz <= high * (1.0 + DECODE_MIX_MARGIN);
}

/* A tone right after the same tone is one tone: a wrong sample had split it. The longer part gives the
 * frequency. */
static void emit_tone(double hz, uint32_t ms)
{
    if (t.adjacent && t.received_count && !t.received[t.received_count - 1u].pause) {
        received_tone *last = &t.received[t.received_count - 1u];

        if (within(last->hz, hz, DECODE_TOLERANCE_SETTLED)) {
            if (ms > last->ms)
                last->hz = hz;
            last->ms += ms;
            return;
        }
    }
    add_received(hz, ms, 0);
    t.adjacent = 1;
}

/* The single samples as one way of reading them sees them: two parts of one count may be joined. */
typedef struct {
    double hz[DECODE_SINGLES_MAX + 1u];
    uint8_t parted[DECODE_SINGLES_MAX + 1u]; /* a part came right before, or it is two parts joined */
    uint8_t count, suspects;
} single_view;

/* Tries one way to call each single sample from the first on a tone, a mix (bit set in mixes) or a wrong
 * count (bit set in drops). A mix needs a tone on both sides and must lie between them. Returns how often two
 * different tones follow each other without a mix, which means that the step fell exactly between two
 * samples, and how many counts were wrong: both rare. 0xFF: not possible. */
static uint8_t count_steps(const single_view *v, uint8_t first, uint8_t mixes, uint8_t drops, double right,
                           double *error)
{
    double previous = t.left_hz;
    uint8_t steps = 0, mixed = 0, count = v->count;

    *error = 0.0;
    for (uint8_t i = first; i < count; i++) {
        double hz = v->hz[i];

        if (drops >> i & 1u) { /* an edge missed or one of its own, and its part lost (920.8 Hz, 983.9 Hz) */
            steps++; /* mostly the count over the step: it stands for the mix there */
            *error += DECODE_DROP_ERROR;
            mixed = 1;
        } else if (mixes >> i & 1u) {
            uint8_t n = (uint8_t)(i + 1u);

            while (n < count && (drops >> n & 1u))
                n++;
            double next = n < count ? v->hz[n] : right;

            if (mixed || (n < count && (mixes >> n & 1u)) || previous == 0.0 || next == 0.0
                || !(between(hz, previous, next) || same_tone(previous, next)))
                return 0xFFu;
            mixed = 1;
        } else {
            double tone_error;

            if (hz > DECODE_SINGLE_TONE_MAX_HZ)
                return 0xFFu;
            if (previous != 0.0 && !mixed && !same_tone(previous, hz)) {
                /* Right before a pause, a sample that comes straight after a sure tone and differs from it
                 * is the end of that tone, made longer by the filters (1284.5 Hz after 1358 Hz); not after a
                 * part of a count above the range. */
                if (right == 0.0 && i + 1u == count && i == first && !v->parted[i])
                    return 0xFFu;
                steps++;
            }
            match_tone(hz, &tone_error);
            *error += tone_error < 0.0 ? -tone_error : tone_error;
            previous = hz;
            mixed = 0;
        }
    }
    if (right != 0.0 && previous != 0.0 && !mixed && !same_tone(previous, right))
        steps++;
    return steps;
}

/* A sample after a pause that may be a part of ten periods is kept, when leaving it out explains the rest as
 * well, only if a tone follows, it is near a tone of the standard and it is not the tone after it. */
static uint8_t worth_keeping(const single_view *v, uint8_t from, uint8_t to, double right)
{
    for (uint8_t i = from; i < to; i++) {
        double error, next = i + 1u < v->count ? v->hz[i + 1u] : right;

        match_tone(v->hz[i], &error);
        if (right == 0.0 || (error < 0.0 ? -error : error) > MATCH_LIMIT_PERCENT
            || same_tone(v->hz[i], next))
            return 0;
    }
    return 1;
}

typedef struct {
    uint8_t found, first, mixes, drops, steps;
    double error;
} single_way;

/* The way with the fewest steps without a mix, if it needs at most one; of two ways alike, the one whose tones
 * are closer to the standard. The first samples after a pause may also be left out (see worth_keeping). */
static single_way best_way(const single_view *v, double right)
{
    single_way best = {0, 0, 0, 0, 0, 0.0};

    if (v->count && v->count <= DECODE_SINGLES_MAX)
        for (int8_t first = (int8_t)v->suspects; first >= 0; first--)
            for (uint16_t ways = 0; ways < (uint16_t)(1u << (2u * v->count)); ways++) {
                uint8_t mixes = (uint8_t)(ways & ((1u << v->count) - 1u)), drops = (uint8_t)(ways >> v->count);
                double error;
                uint8_t steps;

                if ((mixes | drops) & ((1u << first) - 1u) || (mixes & drops))
                    continue;
                steps = count_steps(v, (uint8_t)first, mixes, drops, right, &error);
                if (steps > 1u)
                    continue;
                if (best.found && first != best.first) {
                    if (steps > best.steps
                        || (steps == best.steps && !worth_keeping(v, (uint8_t)first, best.first, right)))
                        continue;
                } else if (best.found && (steps > best.steps || (steps == best.steps && error >= best.error))) {
                    continue;
                }
                best = (single_way){1, (uint8_t)first, mixes, drops, steps, error};
            }
    return best;
}

/* Two counts that an edge of its own split, at a large step between two tones: the first part is short, often
 * above the range (4441.7 Hz, then 1106.0 Hz, together 885 Hz). */
static double joined(double a, double b)
{
    return 1.0 / (1.0 / a + 1.0 / b);
}

/* Which of the single samples since the last sure tone are tones, now that the next one is known (0 for a
 * pause). A sure tone whose first or last sample is off is a mix at that step. Two samples straight after each
 * other may be two parts of one count, or a sample and a part above the range right before it: such a way is
 * taken only if it needs fewer steps than all without. */
static void resolve_singles(double right)
{
    single_view base = {{0}, {0}, t.single_count, t.single_suspects};

    for (uint8_t i = 0; i < base.count && i <= DECODE_SINGLES_MAX; i++) {
        base.hz[i] = t.singles[i];
        base.parted[i] = t.single_part[i] != 0.0;
    }

    single_view best_view = base;
    single_way best = best_way(&base, right);

    for (uint8_t option = 0; option < 3u * base.count && option < 3u * (DECODE_SINGLES_MAX + 1u); option++) {
        single_view v = base;
        uint8_t j = option / 3u, kind = option % 3u, at = j;

        if (kind == 0u && t.single_part[j] != 0.0) {
            v.hz[j] = joined(t.single_part[j], t.singles[j]);
            v.parted[j] = 1;
        } else if (kind == 1u && t.single_part_after[j] != 0.0) {
            v.hz[j] = joined(t.singles[j], t.single_part_after[j]);
            v.parted[j] = 1;
        } else if (kind == 2u && j && t.single_joins[j]) {
            at = j - 1u;
            v.hz[at] = joined(t.singles[at], t.singles[j]);
            v.parted[at] = 1;
            for (uint8_t i = j; i + 1u < v.count && i < DECODE_SINGLES_MAX; i++) {
                v.hz[i] = v.hz[i + 1u];
                v.parted[i] = v.parted[i + 1u];
            }
            v.count--;
            if (v.suspects > at) /* the joined sample may still be a part after a pause */
                v.suspects = v.suspects - 1u > at ? v.suspects - 1u : j;
        } else {
            continue;
        }
        if (v.hz[at] < DECODE_MIN_HZ)
            continue;
        single_way way = best_way(&v, right);

        if (way.found && (!best.found || way.steps < best.steps)) {
            best = way;
            best_view = v;
        }
    }
    t.single_count = 0;
    t.single_suspects = 0;
    if (!best.found)
        return;
    for (uint8_t i = best.first; i < best_view.count; i++)
        if (!((best.mixes | best.drops) >> i & 1u))
            emit_tone(best_view.hz[i], 0);
}

static void sure_tone(double hz, uint32_t ms)
{
    resolve_singles(hz);
    emit_tone(hz, ms);
    t.left_hz = hz;
}

static void run_commit(void)
{
    double hz = t.run_newest;

    t.run_sum += hz;
    t.run_min = !t.run_samples || hz < t.run_min ? hz : t.run_min;
    t.run_max = !t.run_samples || hz > t.run_max ? hz : t.run_max;
    t.run_samples++;
}

static void run_add(double hz, uint32_t now, uint8_t suspect, uint8_t tens)
{
    if (t.run_valid) {
        run_commit();
    } else {
        t.run_valid = 1;
        t.run_suspect = suspect;
        t.run_tens = tens;
        t.run_part = t.part_hz;
        t.run_part_after = 0.0;
        t.run_joins = t.single_just_added;
        t.run_sum = 0.0;
        t.run_samples = 0;
        t.run_start = now;
        t.run_first = hz;
    }
    t.run_newest = hz;
}

static uint8_t run_takes(double hz)
{
    return t.run_valid && within((t.run_sum + t.run_newest) / (t.run_samples + 1u), hz,
                                 t.run_tens ? DECODE_TOLERANCE : DECODE_TOLERANCE_SETTLED);
}

static void add_single(double hz, uint8_t suspect, double part, double part_after, uint8_t joins)
{
    if (suspect && t.single_suspects == t.single_count && t.single_suspects < DECODE_SUSPECTS)
        t.single_suspects++;
    if (t.single_count <= DECODE_SINGLES_MAX) {
        t.single_part[t.single_count] = part;
        t.single_part_after[t.single_count] = part_after;
        t.single_joins[t.single_count] = joins && t.single_count;
        t.singles[t.single_count++] = hz;
    }
}

/* Two samples further apart than clean ones are a tone and a mix, or a tone and its end, which the filters
 * made longer: they are two single samples. From three on, the lowest and the highest do not count. Over
 * single periods a tone of 25 ms has more than twenty samples, and the first ones of a tone still settle: a
 * single sample there is never a tone. */
static void run_close(uint32_t now)
{
    if (!t.run_valid)
        return;
    t.run_valid = 0;
    run_commit();

    double sum = t.run_sum;
    uint32_t samples = t.run_samples;

    if (samples == 2u && t.run_tens && t.run_max - t.run_min > t.run_min * DECODE_MIX_MARGIN) {
        add_single(t.run_first, t.run_suspect, t.run_part, 0.0, t.run_joins);
        add_single(t.run_sum - t.run_first, t.run_suspect > 1u, 0.0, 0.0, 1);
        return;
    }
    if (samples >= DECODE_TRIM_FROM_SAMPLES) {
        sum -= t.run_min + t.run_max;
        samples -= 2u;
    }
    if (t.run_samples < 2u || now - t.run_start < DECODE_MIN_TONE_MS) {
        if (t.run_tens) {
            add_single(sum / samples, t.run_suspect && t.run_samples == 1u, t.run_samples == 1u ? t.run_part : 0.0,
                       t.run_samples == 1u ? t.run_part_after : 0.0, t.run_samples == 1u && t.run_joins);
            t.single_just_added = t.run_samples == 1u;
        }
        return;
    }
    sure_tone(sum / samples, now - t.run_start);
}

/* A pause, or a change of range, parts the tones: no mix lies across it. */
static void part_tones(uint32_t now)
{
    run_close(now);
    resolve_singles(0.0);
    t.left_hz = 0.0;
}

/* The pause starts with the last sample in range: the end of a tone gives one more out of range, or none. */
static void go_silent(uint32_t now)
{
    part_tones(now);
    t.signal_present = 0;
    t.out_of_range = 0;
    t.suspect_next = DECODE_SUSPECTS;
    t.stale_next = 1;
    t.silent_since = t.good_at;
}

static void draw_status(const char *text);

static void signal_back(uint32_t now)
{
    if (t.decode == DECODE_ACTIVE && now - t.silent_since >= DECODE_MIN_PAUSE_MS)
        add_received(0.0, now - t.silent_since, 1);
    t.signal_present = 1;
    t.adjacent = 0;
    if (t.decode == DECODE_READY) {
        t.decode = DECODE_ACTIVE;
        draw_status("ACTIVE");
    }
}

static void draw_status(const char *text)
{
    print_field(32, 6, text, 7);
}

static void draw_received(void)
{
    char text[20];

    for (uint8_t i = 0; i < t.received_count; i++) {
        uint8_t row = (uint8_t)(8u + i * 2u);
        const received_tone *r = &t.received[i];

        blank(2, row, 26);
        if (r->pause) {
            screen_print(9, row, "NULL");
            continue;
        }
        double best_error;
        int8_t best = match_tone(r->hz, &best_error);

        format_frequency(text, round_scaled(r->hz, 10.0));
        screen_print(9, row, text);
        double size = best_error < 0.0 ? -best_error : best_error;

        if (best >= 0 && size <= MATCH_LIMIT_PERCENT) {
            put_fixed(text, (uint32_t)best, 0);
            screen_print(3, row, text);
            if (size > ERROR_WARN_PERCENT)
                screen_put(6, row, 'X');
            char *p = text;
            *p++ = best_error < 0.0 ? '-' : '+';
            put_text(put_fixed(p, round_scaled(size, 10.0), 1), "%");
            screen_print(20, row, text);
        }
    }
}

/* The last samples of the counter, sent as debug messages (DG1) when a sequence has been decoded (of a silence
 * only its first sample):
 * microseconds, count, EE00 bits 4-3 and Hz. They show what the counter does at the start of a tone. */
#define TRACE_SIZE 256u

typedef struct {
    uint32_t us;
    uint16_t count;
    uint8_t range;
    float hz;
} trace_entry;

static trace_entry trace[TRACE_SIZE];
static uint16_t trace_next, trace_count;

static void trace_sample(double hz, uint32_t us)
{
    uint16_t count;
    uint8_t range;

    if (hz == 0.0 && trace_count && trace[(trace_next + TRACE_SIZE - 1u) % TRACE_SIZE].hz == 0.0f)
        return; /* of a silence only its start */
    afcounter_last_raw(&count, &range);
    trace[trace_next] = (trace_entry){us, count, range, (float)hz};
    trace_next = (uint16_t)((trace_next + 1u) % TRACE_SIZE);
    if (trace_count < TRACE_SIZE)
        trace_count++;
}

static void trace_send(void)
{
    uint16_t first = (uint16_t)((trace_next + TRACE_SIZE - trace_count) % TRACE_SIZE);
    uint32_t start = trace[first].us;

    for (uint16_t i = 0; i < trace_count; i++) {
        const trace_entry *s = &trace[(first + i) % TRACE_SIZE];

        hal_debug("tones %lu %u %u %.1f\n", (unsigned long)(s->us - start), (unsigned)s->count,
                  (unsigned)(s->range >> 3), (double)s->hz);
    }
    trace_count = 0;
}

static void decode_reset(void)
{
    for (uint8_t i = 0; i < RECEIVED_TONES_MAX; i++)
        blank(2, (uint8_t)(8u + i * 2u), 26);
    t.received_count = 0;
    t.run_valid = 0;
    t.single_count = 0;
    t.single_suspects = 0;
    t.left_hz = 0.0;
    t.signal_present = 0;
    t.out_of_range = 0;
    t.suspect_next = DECODE_SUSPECTS;
    t.decode = DECODE_READY;
    draw_status("READY");
}

static void decode_finish(uint32_t now)
{
    if (t.signal_present)
        go_silent(now);
    t.decode = DECODE_DONE;
    draw_status("");
    draw_received();
    trace_send();
}

static void decoder_poll(void)
{
    double hz;
    uint32_t now = hal_millis();
    uint32_t us = hal_micros();

    if (t.decode == DECODE_DONE || (uint32_t)(us - t.polled_at) < DECODE_POLL_US)
        return;
    t.polled_at = us;
    if (!afcounter_sample(&hz)) {
        /* The last count of a tone, far too low, may leave the counter on its slow clock, which runs over only
         * after 131 ms: no sample for so long is a pause. Over a tone one comes at least every 11 ms. */
        if (t.signal_present && now - t.good_at >= DECODE_MIN_PAUSE_MS)
            go_silent(now);
        if (t.decode == DECODE_ACTIVE && !t.signal_present && now - t.silent_since >= DECODE_END_PAUSE_MS)
            decode_finish(now);
        return;
    }
    trace_sample(hz, us);
    /* No edge for longer than a count takes, and the counter did not run over: the count is the time since. */
    uint8_t stale = t.stale_next && now - t.sampled_at > DECODE_MAX_COUNT_MS;

    t.stale_next = 0;
    t.sampled_at = now;
    t.single_just_added = 0;

    double part = 0.0;

    if (hz == 0.0) { /* no edges: a pause, and the next sample in range may be a part of ten periods */
        t.suspect_next = DECODE_SUSPECTS;
        if (t.signal_present)
            go_silent(now);
        t.stale_next = 0;
    } else if (stale) { /* the time since the last edge (47527 at 500 kHz, read as 1052 Hz): no part of a tone */
        t.out_of_range = 0;
        if (!t.signal_present && hz >= DECODE_MIN_HZ && hz <= DECODE_MAX_HZ) {
            t.good_at = now;
            signal_back(now);
        }
    } else if (hz < DECODE_MIN_HZ || hz > DECODE_MAX_HZ) { /* one alone is ignored, two in a row are a pause */
        uint16_t count;
        uint8_t range;

        afcounter_last_raw(&count, &range);
        if (t.signal_present && t.out_of_range) {
            go_silent(now);
        } else if (t.signal_present) {
            t.out_of_range = 1;
            if (hz > DECODE_MAX_HZ && range == AFCOUNTER_RANGE_TENS) { /* maybe a part of a count beside it */
                part = hz;
                if (t.run_valid && t.run_samples == 0u)
                    t.run_part_after = hz;
            }
        }
    } else {
        t.out_of_range = 0;
        t.good_at = now;
        if (!t.signal_present)
            signal_back(now);
        uint16_t count;
        uint8_t range;

        afcounter_last_raw(&count, &range);
        uint8_t tens = range == AFCOUNTER_RANGE_TENS;

        /* A change of range parts the tones as a pause does, with counts out of range rather than a mix; the
         * change to ten periods leaves a part of them. */
        if (tens != t.last_tens)
            part_tones(now);
        if (tens && !t.last_tens)
            t.suspect_next = DECODE_SUSPECTS;
        t.last_tens = tens;
        if (run_takes(hz))
            run_add(hz, now, 0, 0);
        else {
            run_close(now);
            run_add(hz, now, t.suspect_next, tens);
        }
        if (t.suspect_next)
            t.suspect_next--;
    }
    t.part_hz = part;
    if (t.decode == DECODE_ACTIVE && !t.signal_present && now - t.silent_since >= DECODE_END_PAUSE_MS)
        decode_finish(now);
    if (t.received_count >= RECEIVED_TONES_MAX)
        decode_finish(now);
}

void tones_received_text(uint8_t index, char *out)
{
    *out = 0;
    if (index >= t.received_count || t.decode != DECODE_DONE)
        return;
    if (t.received[index].pause)
        return;
    if (!t.report_numbers) {
        format_frequency(out, round_scaled(t.received[index].hz, 10.0));
        return;
    }
    double error;
    int8_t number = match_tone(t.received[index].hz, &error);
    double size = error < 0.0 ? -error : error;

    if (number >= 0 && size <= MATCH_LIMIT_PERCENT) {
        char *p = put_fixed(out, (uint32_t)number, 0);

        *p++ = ' ';
        *p++ = error < 0.0 ? '-' : '+';
        put_text(put_fixed(p, round_scaled(size, 10.0), 1), "%");
    }
}

void tones_report_numbers(uint8_t on)
{
    t.report_numbers = on;
}

void tones_poll(void)
{
    sequencer_poll();
    if (t.view == VIEW_RECEIVE)
        decoder_poll();
}

uint8_t tones_continuous(void)
{
    return t.mode == SEND_CONTINUOUS;
}

/* ---- screens ------------------------------------------------------------------------------ */

static void draw_menu(void)
{
    screen_clear();
    title(4, "TONES STANDARD MENU");
    box(POS_0, 11, t.transmit ? "TWO TONES" : "SUB-AUDIBLE");
    box(POS_1, 11, "CCIR");
    box(POS_2, 11, "ZVEI");
    box(POS_3, 11, "DZVEI");
    box(POS_4, 11, "EEA");
    box(POS_5, 11, "USER DEFINE");
    box(POS_6, 11, "RETURN");
    t.view = VIEW_MENU;
}

static void draw_sat_values(void)
{
    char text[20];

    format_frequency(text, app_sat_freq());
    print_field(16, 4, text, 10);
    if (app_sat_is_am()) {
        put_text(put_fixed(text, app_sat_level(), 0), "%");
        print_field(16, 11, text, 10);
    } else if (app_sat_is_pm()) {
        put_radians(text, app_sat_level());
        print_field(16, 11, text, 10);
    } else {
        format_mod_level(text, app_sat_level());
        print_field(16, 11, text, 10);
    }
}

static void draw_sat(void)
{
    screen_clear();
    title(10, "RX SUB-AUDIBLE TONE");
    screen_print(5, 4, "FREQUENCY:");
    screen_print(5, 6, "USE DATA ENTRY KEYS");
    screen_print(5, 11, app_sat_is_am() ? "AM  LEVEL:" : (app_sat_is_pm() ? SAT_LABEL_PM : "FM  LEVEL:"));
    screen_print(5, 13, "USE DATA ENTRY KEYS");
    screen_print(5, 17, "AUDIBLE TONE MODULATION");
    screen_print(5, 19, "FREQUENCY NOW: 1kHz");
    box(POS_1, 9, "FREQUENCY");
    box(POS_3, 9, "MOD LEVEL");
    box(POS_5, 9, app_sat_on() ? "STOP TONE" : "SEND TONE");
    box(POS_6, 9, "RETURN");
    t.view = VIEW_SAT;
    start_entry(ENTRY_NONE);
    draw_sat_values();
}

static void draw_two_tone(void)
{
    screen_clear();
    title(16, "TWO TONE");
    screen_print(2, 4, "SECOND AUDIO TONE OF 1KHz");
    box(POS_5, 9, app_two_tone() ? "STOP TONE" : "SEND TONE");
    box(POS_6, 9, "RETURN");
    t.view = VIEW_TWO_TONE;
}

static uint8_t list_row(uint8_t index)
{
    return (uint8_t)(10u + index * 2u);
}

static void draw_list_entry(uint8_t index)
{
    char text[20];
    uint8_t row = list_row(index);
    int8_t tone = t.list[index];

    blank(2, row, 20);
    blank(2, (uint8_t)(row + 1u), 20);
    if (tone == TONE_EMPTY)
        return;
    if (tone == TONE_NULL) {
        screen_print(8, row, "NULL");
        return;
    }
    put_fixed(text, (uint32_t)tone, 0);
    screen_print(3, row, text);
    format_frequency(text, shifted_tenths((uint8_t)tone));
    screen_print(8, row, text);
    if (t.extended && index + EXTENDED_FROM_LAST == t.count)
        screen_put(5, row, 'E');
}

static void draw_list_cursor(void)
{
    if (t.cursor < SENT_TONES_MAX)
        screen_put((uint8_t)(3u + t.entry_len), (uint8_t)(list_row(t.cursor) + 1u), SCREEN_CURSOR);
}

static void draw_tone_list(void)
{
    for (uint8_t i = 0; i < SENT_TONES_MAX; i++)
        draw_list_entry(i);
    draw_list_cursor();
}

static void draw_shift(void)
{
    char text[8];
    char *p = text;

    blank(19, 21, 5);
    blank(20, 23, 6);
    if (t.entry_kind == ENTRY_SHIFT || t.shift)
        screen_print(19, 21, "SHIFT");
    if (!t.shift)
        return;
    *p++ = t.shift < 0 ? '-' : '+';
    put_text(put_fixed(p, (uint32_t)(t.shift < 0 ? -t.shift : t.shift), 0), "%");
    screen_print(20, 23, text);
}

static void draw_send_frame(void)
{
    screen_put(24, 9, 0xEEu);
    screen_put(24, 17, 0xEEu);
    for (uint8_t row = 10; row <= 16; row++)
        screen_put(24, row, 0xE0u);
    for (uint8_t col = 25; col <= 26; col++) {
        screen_put(col, 9, 0xEEu);
        screen_put(col, 13, 0xEEu);
        screen_put(col, 17, 0xEEu);
    }
}

static void draw_mod_summary(uint8_t col)
{
    char text[20];

    app_format_tone_mod(text);
    screen_print(col, 2, text);
}

static void draw_send(void)
{
    screen_clear();
    title(11, "RX SEQUENTIAL TONE");
    screen_print(0, 2, "STANDARD:");
    screen_print(10, 2, standard_name());
    draw_mod_summary(25);
    screen_print(9, 4, "ENTER TONE NUMBER");
    screen_print(9, 6, "USING DATA KEYS");
    screen_print(2, 8, "TONE   FREQ   TRANSMIT");
    for (uint8_t col = 2; col < 6; col++)
        screen_put(col, 9, SCREEN_UNDERLINE);
    for (uint8_t col = 9; col < 13; col++)
        screen_put(col, 9, SCREEN_UNDERLINE);
    for (uint8_t col = 16; col < 24; col++)
        screen_put(col, 9, SCREEN_UNDERLINE);
    draw_send_frame();
    box(POS_1, 10, "NEXT TONE");
    box(POS_2, 10, "TONE BURST");
    box(POS_3, 10, t.mode == SEND_CONTINUOUS ? "STOP TONES" : "CONTINUOUS");
    box(POS_4, 10, "TONE STEP");
    box(POS_5, 10, "FREQ SHIFT");
    box(POS_6, 10, "RETURN");
    box(POS_7, 10, t.extended ? "CANCEL E" : "EXTENDED");
    t.view = VIEW_SEND;
    start_entry(ENTRY_TONE_NUMBER);
    draw_tone_list();
    draw_shift();
}

static void draw_receive(void)
{
    screen_clear();
    title(11, "TX SEQUENTIAL TONE");
    screen_print(0, 2, "STANDARD:");
    screen_print(10, 2, standard_name());
    draw_mod_summary(25);
    screen_print(2, 5, "TONE    FREQ      ERROR");
    for (uint8_t col = 2; col < 6; col++)
        screen_put(col, 6, SCREEN_UNDERLINE);
    for (uint8_t col = 10; col < 14; col++)
        screen_put(col, 6, SCREEN_UNDERLINE);
    for (uint8_t col = 20; col < 25; col++)
        screen_put(col, 6, SCREEN_UNDERLINE);
    box(POS_2, 6, "RESET");
    box(POS_6, 6, "RETURN");
    t.view = VIEW_RECEIVE;
    decode_reset();
}

static void draw_user_duration(void)
{
    char text[12];

    put_text(put_fixed(text, base_duration_ms(), 0), "\x27!");
    print_field(27, 17, text, 7);
}

static void draw_user_row(uint8_t index)
{
    char text[20];
    uint8_t row = (uint8_t)(2u + index * 2u);

    put_fixed(text, index, 0);
    print_field(1, row, "", 4);
    screen_print(index < 10u ? 2u : 1u, row, text);
    format_frequency(text, user_tenths(index));
    print_field(6, row, text, 10);
}

static void draw_user_cursor(void)
{
    uint8_t row = (uint8_t)(3u + t.user_cursor * 2u);

    blank(6, row, 11);
    screen_put((uint8_t)(6u + t.entry_len), row, SCREEN_CURSOR);
}

static void draw_user(void)
{
    screen_clear();
    screen_print(1, 0, "TONE   FREQ");
    screen_print(18, 0, "USER DEFINED STANDARD");
    for (uint8_t col = 1; col < 5; col++)
        screen_put(col, 1, SCREEN_UNDERLINE);
    for (uint8_t col = 8; col < 12; col++)
        screen_put(col, 1, SCREEN_UNDERLINE);
    for (uint8_t col = 18; col < 39; col++)
        screen_put(col, 1, SCREEN_UNDERLINE);
    screen_print(17, 2, "ENTER FREQ USING");
    screen_print(17, 4, "DATA KEYS");
    screen_print(17, 10, "ENTER TONE DURATION");
    screen_print(17, 12, "IN \x27!");
    screen_print(17, 17, "DURATION:");
    box(POS_1, 9, "NEXT TONE");
    box(POS_3, 9, "DURATION");
    box(POS_4, 2, "\x27!");
    box(POS_5, 9, "CONTINUE");
    box(POS_6, 9, "RETURN");
    t.view = VIEW_USER;
    start_entry(ENTRY_USER_FREQ);
    for (uint8_t i = 0; i < TONE_NUMBERS; i++)
        draw_user_row(i);
    draw_user_duration();
    draw_user_cursor();
}

/* ---- keys --------------------------------------------------------------------------------- */

static void close_tones(void)
{
    t.view = VIEW_CLOSED;
    app_restore_screen();
}

/* Continues into the sequential screen for the chosen standard. */
static void open_standard(uint8_t standard)
{
    t.standard = standard;
    if (t.transmit) {
        draw_receive();
    } else {
        t.shift = 0;
        draw_send();
    }
}

static void menu_key(uint8_t code)
{
    switch (code) {
    case SK_0:
        if (t.transmit)
            draw_two_tone();
        else
            draw_sat();
        break;
    case SK_1:
        open_standard(0);
        break;
    case SK_2:
        open_standard(1);
        break;
    case SK_3:
        open_standard(2);
        break;
    case SK_4:
        open_standard(3);
        break;
    case SK_5:
        t.standard = USER_STANDARD;
        t.user_cursor = 0;
        draw_user();
        break;
    case SK_6:
        close_tones();
        break;
    default:
        break;
    }
}

static void entry_add(uint8_t code, uint8_t col, uint8_t row, uint8_t width)
{
    int8_t c = entry_char(code);

    if (c && t.entry_len + 1u < ENTRY_SIZE) {
        t.entry[t.entry_len++] = (char)c;
        show_entry(col, row, width);
    }
}

/*
 * The scale of the tone level for a unit key, or 0 if the key does not suit the modulation: the
 * kind is the generator's, so only % for AM, the PM key (rad) for PM, and Hz or kHz for FM.
 */
static int32_t sat_level_scale(uint8_t code)
{
    if (app_sat_is_am())
        return code == KEY_AM_PERCENT ? 1 : 0;
    if (app_sat_is_pm())
        return code == KEY_PM ? 10000 : 0; /* 0.0001 rad */
    return code == KEY_HZ ? 10 : (code == KEY_KHZ ? 10000 : 0);
}

static void end_sat_entry(uint8_t row)
{
    blank(16, (uint8_t)(row + 1u), 10);
    start_entry(ENTRY_NONE);
    draw_sat_values();
}

/* A value that does not fit, or a unit key that does not suit, leaves the entry open. */
static void sat_key(uint8_t code)
{
    int32_t value;
    uint8_t row = t.entry_kind == ENTRY_SAT_LEVEL ? 11u : 4u;

    if (code == SK_1 || code == SK_3) {
        start_entry(code == SK_1 ? ENTRY_SAT_FREQ : ENTRY_SAT_LEVEL);
        row = code == SK_1 ? 4u : 11u;
        show_entry(16, row, 10);
    } else if (code == SK_5) {
        app_sat_toggle();
        draw_sat();
    } else if (code == SK_6) {
        close_tones();
    } else if (t.entry_kind != ENTRY_NONE && entry_char(code)) {
        entry_add(code, 16, row, 10);
    } else if (t.entry_kind != ENTRY_NONE && code == KEY_DELETE) {
        if (t.entry_len)
            t.entry_len--;
        show_entry(16, row, 10);
    } else if (t.entry_kind == ENTRY_SAT_FREQ && (code == KEY_HZ || code == KEY_KHZ)) {
        if (parse_entry(t.entry, t.entry_len, code == KEY_KHZ ? 10000 : 10, &value) && value >= 0
            && app_sat_set_freq((uint32_t)value))
            end_sat_entry(row);
    } else if (t.entry_kind == ENTRY_SAT_LEVEL && sat_level_scale(code)) {
        if (!parse_entry(t.entry, t.entry_len, sat_level_scale(code), &value) || value < 0)
            return;
        if (!app_sat_is_am() && value > (int32_t)SAT_LEVEL_MAX)
            value = SAT_LEVEL_MAX; /* FM and PM: as far as the DAC goes */
        if (app_sat_set_level((uint32_t)value))
            end_sat_entry(row);
    }
}

static void two_tone_key(uint8_t code)
{
    if (code == SK_5) {
        app_two_tone_toggle();
        draw_two_tone();
    } else if (code == SK_6) {
        close_tones();
    }
}

static void commit_tone(void)
{
    int8_t tone = TONE_NULL;

    if (t.entry_len) {
        int32_t value;

        if (!parse_entry(t.entry, t.entry_len, 1, &value) || value < 0 || value >= (int32_t)TONE_NUMBERS)
            return;
        tone = (int8_t)value;
    }
    if (t.cursor >= t.count && t.count < SENT_TONES_MAX)
        t.count = (uint8_t)(t.cursor + 1u);
    t.list[t.cursor] = tone;
    start_entry(ENTRY_TONE_NUMBER);
    t.cursor = (uint8_t)((t.cursor + 1u) % SENT_TONES_MAX);
    draw_tone_list();
}

static void toggle_extended(void)
{
    if (!t.extended && t.count < EXTENDED_FROM_LAST)
        return;
    t.extended = !t.extended;
    draw_send();
}

static void send_key(uint8_t code)
{
    if (t.entry_kind == ENTRY_SHIFT) {
        if (code == SK_5 || code == KEY_DELETE) {
            int32_t value = 0;

            if (t.entry_len && parse_entry(t.entry, t.entry_len, 1, &value)
                && value >= -SHIFT_MAX && value <= SHIFT_MAX) {
                t.shift = (int8_t)value;
                draw_tone_list();
            }
            blank(22, 24, 6);
            start_entry(ENTRY_TONE_NUMBER);
            draw_shift();
            return;
        }
        if (entry_char(code)) {
            entry_add(code, 22, 23, 6);
            return;
        }
    }
    switch (code) {
    case SK_1:
        commit_tone();
        break;
    case SK_2:
        stop_sending();
        start_sending(SEND_BURST);
        break;
    case SK_3:
        if (t.mode == SEND_CONTINUOUS) {
            stop_sending();
        } else {
            stop_sending();
            start_sending(SEND_CONTINUOUS);
        }
        draw_send();
        break;
    case SK_4:
        step_tone();
        break;
    case SK_5:
        start_entry(ENTRY_SHIFT);
        draw_shift();
        show_entry(22, 23, 6);
        break;
    case SK_6:
        close_tones();
        break;
    case SK_7:
        toggle_extended();
        break;
    case KEY_DELETE:
        if (t.cursor < t.count) {
            t.list[t.cursor] = TONE_NULL;
            start_entry(ENTRY_TONE_NUMBER);
            draw_tone_list();
        }
        break;
    default:
        if (entry_char(code) && code != KEY_POINT && code != KEY_MINUS && t.cursor < SENT_TONES_MAX
            && t.entry_len + 1u < TONE_ENTRY_SIZE) {
            int8_t c = entry_char(code);

            t.entry[t.entry_len++] = (char)c;
            t.entry[t.entry_len] = 0;
            print_field(3, list_row(t.cursor), t.entry, 2);
            blank(3, (uint8_t)(list_row(t.cursor) + 1u), 4);
            draw_list_cursor();
        }
        break;
    }
}

static void receive_key(uint8_t code)
{
    if (code == SK_2) {
        decode_reset();
    } else if (code == SK_6) {
        close_tones();
    }
}

static void next_user_tone(void)
{
    blank(6, (uint8_t)(3u + t.user_cursor * 2u), 11);
    start_entry(ENTRY_USER_FREQ);
    t.user_cursor = (uint8_t)((t.user_cursor + 1u) % TONE_NUMBERS);
    draw_user_cursor();
}

static void user_key(uint8_t code)
{
    int32_t value;
    uint8_t row = (uint8_t)(2u + t.user_cursor * 2u);

    switch (code) {
    case SK_1:
        draw_user_row(t.user_cursor);
        next_user_tone();
        return;
    case SK_3:
        start_entry(ENTRY_DURATION);
        show_entry(27, 17, 7);
        return;
    case SK_5:
        open_standard(USER_STANDARD);
        return;
    case SK_6:
        close_tones();
        return;
    default:
        break;
    }

    if (t.entry_kind == ENTRY_DURATION) {
        if (entry_char(code) && code != KEY_MINUS) {
            entry_add(code, 27, 17, 7);
        } else if (code == KEY_MILLISECONDS) {
            if (parse_entry(t.entry, t.entry_len, 1, &value) && value >= (int32_t)USER_DURATION_MIN_MS
                && value <= (int32_t)USER_DURATION_MAX_MS) {
                param_set_word(USER_DURATION_ADDRESS, (uint16_t)(value * 10));
                blank(27, 18, 7);
                draw_user_duration();
                start_entry(ENTRY_USER_FREQ);
                draw_user_cursor();
            }
        }
        return;
    }

    if (entry_char(code) && code != KEY_MINUS) {
        entry_add(code, 6, row, 10);
    } else if (code == KEY_DELETE) {
        if (t.entry_len)
            t.entry_len--;
        show_entry(6, row, 10);
    } else if (code == KEY_HZ || code == KEY_KHZ || code == KEY_MHZ) {
        int32_t scale = code == KEY_HZ ? 10 : (code == KEY_KHZ ? 10000 : 10000000);

        if (!parse_entry(t.entry, t.entry_len, scale, &value) || value < (int32_t)USER_MIN || value > (int32_t)USER_MAX)
            return;
        param_set_word((uint16_t)(USER_FREQ_ADDRESS + t.user_cursor * 2u),
                   (uint32_t)value < USER_FREQ_TENTHS_LIMIT ? (uint16_t)value
                                                            : (uint16_t)(USER_FREQ_HZ_FLAG | (uint16_t)(value / 10)));
        draw_user_row(t.user_cursor);
        next_user_tone();
    }
}

void tones_init(void)
{
    t.view = VIEW_CLOSED;
    t.mode = SEND_IDLE;
    t.count = t.cursor = 0;
    t.shift = 0;
    t.extended = 0;
    for (uint8_t i = 0; i < SENT_TONES_MAX; i++)
        t.list[i] = TONE_EMPTY;
}

void tones_open(uint8_t transmit)
{
    t.transmit = transmit;
    draw_menu();
}

void tones_open_two_tone(void)
{
    t.transmit = 1;
    draw_two_tone();
}

uint8_t tones_active(void)
{
    return t.view != VIEW_CLOSED;
}

void tones_key(uint8_t code)
{
    switch (t.view) {
    case VIEW_MENU:
        menu_key(code);
        break;
    case VIEW_SAT:
        sat_key(code);
        break;
    case VIEW_TWO_TONE:
        two_tone_key(code);
        break;
    case VIEW_SEND:
        send_key(code);
        break;
    case VIEW_RECEIVE:
        receive_key(code);
        break;
    case VIEW_USER:
        user_key(code);
        break;
    default:
        break;
    }
}

void tones_redraw(void)
{
    switch (t.view) {
    case VIEW_MENU:
        draw_menu();
        break;
    case VIEW_SAT:
        draw_sat();
        break;
    case VIEW_TWO_TONE:
        draw_two_tone();
        break;
    case VIEW_SEND:
        draw_send();
        break;
    case VIEW_RECEIVE:
        draw_receive();
        draw_received();
        break;
    case VIEW_USER:
        draw_user();
        break;
    default:
        break;
    }
}
