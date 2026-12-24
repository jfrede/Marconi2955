#include "help.h"

#include "app.h"
#include "format.h"
#include "keys.h"
#include "level.h"
#include "params.h"
#include "response.h"
#include "selftest.h"
#include "service.h"
#include "screen.h"
#include "shack.h"
#include "tx.h"
#include "version.h" /* written by version.sh during the build */

#define FIRMWARE_NAME "2955 OPEN FIRMWARE DK3JF"

/* The mode keys beside the screen, from the top. */
#define POS_TX 0u
#define POS_RX 1u
#define POS_DUPLEX 2u
#define POS_TONES 3u
#define POS_BAR_CHART 4u
#define POS_SCOPE 5u
#define POS_HOLD 6u

#define MENU_BOX_WIDTH 19u
#define MENU_TEXT_COL 19u
#define PAGE_BOX_WIDTH 9u
#define PAGE_TEXT_COL 29u
#define PARAM_LABEL_COL 6u
#define PARAM_VALUE_COL 22u
#define PARAM_VALUE_WIDTH 6u
#define ROW_PER_KEY 4u
#define AF_ATTEN_ROW 9u /* beside the DUPLEX key */
#define EXT_ROW_N 13u   /* beside the TONES key */
#define EXT_ROW_BNC 17u /* beside the BAR CHART key */
#define ATTEN_ENTRY_MAX 5u
#define ATTEN_KNOB_STEP 10 /* 1 dB, in 0.1 dB */
#define ACCESS_KEYS 3u
#define TITLE_LABEL_COL 1u

typedef enum {
    VIEW_CLOSED,
    VIEW_MENU,
    VIEW_SHACK,
    VIEW_TEXT,
    VIEW_PARAMS_1,
    VIEW_PARAMS_2,
} help_view;

typedef struct {
    uint8_t row;
    const char *text;
} text_line;

typedef struct {
    const char *title;
    const text_line *lines;
    uint8_t line_count;
} text_page;

static help_view view;
static uint8_t shack_position;
static uint8_t access_position; /* 0, or the next key of the calibration menu sequence */
static char atten_entry[ATTEN_ENTRY_MAX + 1u];
static uint8_t atten_entry_len;
static uint8_t atten_entry_row; /* 0 while no attenuator value is being typed */
static uint8_t atten_knob_used; /* the knob has set atten_knob_value since the entry began */
static int16_t atten_knob_value; /* 0.1 dB */
static const text_page *pages;
static uint8_t page_count, page_index;

/* ---- the operating summaries, in this firmware's own words ----------------------------- */

static const text_line transmitter_lines[] = {
    {4, " MODE                 TX"},
    {6, " MODULATION KIND      FM, AM OR PM"},
    {7, "                      AM AGAIN: USB, LSB"},
    {8, " DEMOD FILTER         BAND PASS,"},
    {9, "                      LOW PASS"},
    {11, " WAVEFORM             SCOPE, BAR CHART"},
    {13, " DISTORTION AT 1 kHz  DISTN"},
    {15, " MANUAL TUNING        FREQ, VALUE, UNIT"},
    {17, " AF GENERATOR         AF GEN, FREQ OR"},
    {18, "                      LEVEL, VALUE, UNIT"},
    {20, " STEP SIZE            INCR BEFORE VALUE"},
    {22, " AMATEUR BANDS        FREQ UP/DOWN"},
    {23, "                      WITHOUT INCR"},
    {25, " VARIABLE ADJUSTS THE"}, /* left of the RETURN box */
    {26, " HIGHLIGHTED FIELD."},
    {28, " LOW PASS SWITCHES BETWEEN"},
    {29, " 50 kHz AND 300 Hz."},
};

static const text_line receiver_lines_1[] = {
    {4, " MODE                 RX"},
    {6, " AF FILTER            BAND PASS,"},
    {7, "                      LOW PASS"},
    {9, " SINAD OR S/N         SINAD S/N"},
    {11, " DISTORTION AT 1 kHz  DISTN"},
    {13, " LEVEL IN dBV         DISTN OFF"},
    {15, " dBV OR dBR           dB"},
    {17, " COUPLING             AC/DC, ONLY WITH"},
    {18, "                      DISTN OFF"},
    {28, " LOW PASS SWITCHES BETWEEN"},
    {29, " 50 kHz AND 300 Hz."},
};

static const text_line receiver_lines_2[] = {
    {4, " RF GENERATOR         RF GEN, FREQ OR"},
    {5, "                      LEVEL, VALUE, UNIT"},
    {7, " MODULATION           SET MOD, FREQ OR"},
    {8, "                      LEVEL, VALUE, UNIT"},
    {10, " STEP SIZE            INCR BEFORE VALUE"},
    {12, " SOCKET               SELECT, ALSO FOR"},
    {13, "                      THE TX TEST"},
    {14, " MODULATION ON/OFF    MOD ON/OFF"},
    {16, " WAVEFORM             SCOPE, BAR CHART"},
    {19, " VARIABLE ADJUSTS THE"},
    {20, " HIGHLIGHTED FIELD."},
};

/* Not in the original. Below row 19 only short lines, clear of the CONTINUE and RETURN boxes. */
static const text_line receiver_lines_3[] = {
    {4, " SENSITIVITY          SINAD S/N, VALUE,"},
    {5, "                      dB"},
    {7, " THE SEARCH STARTS AT S9. TURN THE"},
    {8, " RECEIVER TO 0.1 - 3 V AF. FOR SINAD"},
    {9, " THE TONE MUST BE 1 kHz. ANY KEY"},
    {10, " STOPS THE SEARCH."},
    {12, " AMATEUR BANDS        FREQ UP/DOWN"},
    {13, "                      WITHOUT INCR"},
    {15, " S UNITS              LEVEL UP/DOWN"},
    {16, "                      WITHOUT INCR"},
    {18, " SSB TEST             AM AGAIN: USB,"},
    {19, "                      AGAIN: LSB"},
    {21, " THE GENERATOR IS 1 kHz"}, /* left of the CONTINUE and RETURN boxes */
    {22, " ABOVE OR BELOW GEN FREQ,"},
    {23, " WITH AM AT 0 %."},
};

static const text_line duplex_lines[] = {
    {4, " MODE                 DUPLEX"},
    {6, " ONE OR TWO PORT      SELECT"},
    {8, " RF GENERATOR         RF GEN, FREQ OR"},
    {9, "                      LEVEL, VALUE, UNIT"},
    {11, " MODULATION LEVEL     SET MOD, LEVEL,"},
    {12, "                      VALUE, UNIT"},
    {14, " AF GENERATOR LEVEL   AF GEN, LEVEL,"},
    {15, "                      VALUE, UNIT"},
    {17, " TRANSMITTER FREQ     FREQ, VALUE, UNIT"},
    {19, " SINAD OR S/N         SINAD S/N"},
    {21, " DISTORTION AT 1 kHz  DISTN"},
    {23, " AF FILTER            BAND/LOW PASS"}, /* one row: the RETURN box starts below it */
    {27, " GENERATOR STEP SIZES COME FROM"},
    {28, " THE RECEIVER TEST."},
};

#define LINES(array) (array), (uint8_t)(sizeof(array) / sizeof((array)[0]))
#define PAGE_COUNT(array) ((uint8_t)(sizeof(array) / sizeof((array)[0])))

static const text_page transmitter_pages[] = {{"TRANSMITTER TEST HELP", LINES(transmitter_lines)}};
static const text_page receiver_pages[] = {
    {"RECEIVER TEST HELP", LINES(receiver_lines_1)},
    {"RECEIVER TEST HELP", LINES(receiver_lines_2)},
    {"RECEIVER TEST HELP", LINES(receiver_lines_3)},
};
static const text_page duplex_pages[] = {{"DUPLEX TEST HELP", LINES(duplex_lines)}};
static const text_line audio_lines[] = {
    {4, " MODE                 AF GEN IN RX"},
    {6, " GENERATOR            FREQ OR LEVEL,"},
    {7, "                      VALUE, UNIT"},
    {9, " STEP SIZE            INCR BEFORE VALUE"},
    {11, " SECOND TONE OF 1 kHz TONES"},
    {13, " DISTORTION AT 1 kHz  DISTN"},
    {15, " dBV OR dB RELATIVE   dB"},
    {17, " AF FILTER            BAND PASS,"},
    {18, "                      LOW PASS"},
    {20, " BACK TO THE RECEIVER RX"},
    {27, " THE GENERATOR AND THE VOLTMETER RUN"}, /* below the RETURN box */
    {28, " TOGETHER: CONNECT THE UNIT BETWEEN"},
    {29, " AF GEN OUTPUT AND AF INPUT."},
};

static const text_page audio_pages[] = {{"AUDIO TEST HELP", LINES(audio_lines)}};

/* ---- drawing --------------------------------------------------------------------------- */

static void labelled_box(uint8_t position, uint8_t width, uint8_t text_col, const char *text)
{
    screen_softkey_box(position, width);
    screen_print(text_col, (uint8_t)(position * ROW_PER_KEY + 1u), text);
}

static void page_box(uint8_t position, const char *text)
{
    labelled_box(position, PAGE_BOX_WIDTH, PAGE_TEXT_COL, text);
}

static void underline(uint8_t col, uint8_t row, uint8_t length)
{
    for (uint8_t i = 0; i < length; i++)
        screen_put((uint8_t)(col + i), row, SCREEN_UNDERLINE);
}

static void draw_title(uint8_t col, const char *title)
{
    uint8_t length = 0;

    while (title[length])
        length++;
    screen_print(col, 0, title);
    underline(col, 1, length);
}

static void draw_menu(void)
{
    static const char *const entries[] = {
        "TRANSMITTER TESTING", "RECEIVER TESTING", "DUPLEX TESTING", "AUDIO TESTING",
        "CHANGE PARAMETERS",   "SELF TEST",        "RETURN",
    };

    screen_clear();
    draw_title(5, "HELP");
    screen_print(1, 3, "PRESS THE BLUE");
    screen_print(1, 5, "MODE KEY NEXT");
    screen_print(1, 7, "TO THE TOPIC");
    for (uint8_t i = 0; i < sizeof entries / sizeof entries[0]; i++)
        labelled_box(i, MENU_BOX_WIDTH, MENU_TEXT_COL, entries[i]);
    screen_print(1, 29, FIRMWARE_NAME);
    screen_print(1, 30, "VERSION " FIRMWARE_VERSION);
    /* Not in the original: whether the RF level follows a frequency response table (response.h). */
    screen_print(1, 31, "FREQ RESPONSE CORR: ");
    screen_print(21, 31, response_status_text());
    shack_position = 0;
    view = VIEW_MENU;
}

static void draw_text_page(void)
{
    const text_page *page = &pages[page_index];

    screen_clear();
    draw_title(TITLE_LABEL_COL, page->title);
    if (page_count > 1u) {
        screen_put(33, 0, (uint8_t)('1' + page_index));
        screen_print(34, 0, " OF ");
        screen_put(38, 0, (uint8_t)('0' + page_count));
    }
    for (uint8_t i = 0; i < page->line_count; i++)
        screen_print(0, page->lines[i].row, page->lines[i].text);
    if (page_count > 1u)
        page_box(POS_SCOPE, "CONTINUE");
    page_box(POS_HOLD, "RETURN");
    view = VIEW_TEXT;
}

static void open_pages(const text_page *first, uint8_t count)
{
    pages = first;
    page_count = count;
    page_index = 0;
    draw_text_page();
}

static void print_value(uint8_t row, const char *text)
{
    uint8_t col = PARAM_VALUE_COL;

    for (; col < PARAM_VALUE_COL + PARAM_VALUE_WIDTH; col++)
        screen_put(col, row, ' ');
    screen_print(PARAM_VALUE_COL, row, text);
}

static void print_attenuation(uint8_t row, int16_t tenths)
{
    char text[12];

    if (tenths)
        put_text(put_fixed(text, (uint32_t)tenths, 1), "dB");
    else
        put_text(text, "OFF");
    print_value(row, text);
}

/* Page 2 has three attenuators, each known by the row of its value. */
static int16_t attenuator_at(uint8_t row)
{
    if (row == AF_ATTEN_ROW)
        return tx_af_attenuator();
    return level_external_attenuator(row == EXT_ROW_BNC);
}

static int16_t attenuator_max_at(uint8_t row)
{
    return row == AF_ATTEN_ROW ? TX_AF_ATTENUATOR_MAX : LEVEL_EXTERNAL_MAX;
}

static void store_attenuator_at(uint8_t row, int16_t tenths_db)
{
    if (row == AF_ATTEN_ROW)
        tx_store_af_attenuator(tenths_db);
    else
        level_store_external_attenuator(row == EXT_ROW_BNC, tenths_db);
}

static void print_atten_value(uint8_t row)
{
    print_attenuation(row, attenuator_at(row));
}

static void draw_params_values(void)
{
    if (view == VIEW_PARAMS_1) {
        if (!param_get(PARAM_NO_EMF_CHOICE))
            print_value(5, param_get(PARAM_LEVEL_EMF) ? "EMF" : "PD");
        print_value(9, param_get(PARAM_STORE_DISABLE) ? "OFF" : (param_power_on_recall() ? "RECALL" : "ON"));
        print_value(13, param_get(PARAM_COUNTER_FINE) ? "1Hz" : "10Hz");
        print_value(17, param_get(PARAM_SN_DEFAULT) ? "S/N" : "SINAD");
    } else {
        print_value(5, param_get(PARAM_AF_600_OHM) ? "ON" : "OFF");
        print_atten_value(AF_ATTEN_ROW);
        print_atten_value(EXT_ROW_N);
        print_atten_value(EXT_ROW_BNC);
    }
}

static void draw_params_header(uint8_t page_col, const char *page_text)
{
    screen_clear();
    screen_print(page_col, 0, page_text);
    screen_print(PARAM_LABEL_COL, 2, "PARAMETER");
    underline(PARAM_LABEL_COL, 3, 9);
    screen_print(21, 2, "SET TO");
    underline(21, 3, 6);
    page_box(POS_SCOPE, "CONTINUE");
    page_box(POS_HOLD, "RETURN");
}

static void draw_params_1(void)
{
    draw_params_header(33, "1 OF 2");
    if (!param_get(PARAM_NO_EMF_CHOICE)) {
        screen_print(PARAM_LABEL_COL, 5, "RF LEVEL");
        page_box(POS_RX, "PD-EMF");
    }
    screen_print(PARAM_LABEL_COL, 9, "STORE FUNCTION");
    page_box(POS_DUPLEX, "ON-OFF-RC");
    screen_print(PARAM_LABEL_COL, 12, "RF COUNTER");
    screen_print(PARAM_LABEL_COL, 14, "RESOLUTION");
    page_box(POS_TONES, "10Hz-1Hz");
    screen_print(PARAM_LABEL_COL, 17, "DEFAULT");
    page_box(POS_BAR_CHART, "SINAD-S/N");
    view = VIEW_PARAMS_1;
    draw_params_values();
}

/*
 * The original has the two accessories, with a fixed 20 dB AF attenuator; its value and the
 * external attenuators below are our own.
 */
static void draw_params_2(void)
{
    draw_params_header(28, "PAGE 2 OF 2");
    screen_print(0, 5, "AF 600" SCREEN_OHM " dBm ACCESSORY");
    page_box(POS_RX, "ON-OFF");
    screen_print(0, AF_ATTEN_ROW - 1u, "AF GEN ATTEN");
    screen_print(0, AF_ATTEN_ROW + 1u, "ACCESSORY");
    page_box(POS_DUPLEX, "SET");
    screen_print(0, EXT_ROW_N, "EXT ATTEN AT N");
    page_box(POS_TONES, "SET");
    screen_print(0, EXT_ROW_BNC, "EXT ATTEN AT BNC");
    page_box(POS_BAR_CHART, "SET");
    atten_entry_row = 0;
    atten_knob_used = 0;
    view = VIEW_PARAMS_2;
    draw_params_values();
}

/* ---- keys ------------------------------------------------------------------------------ */

static void close_help(void)
{
    view = VIEW_CLOSED;
    app_restore_screen();
}

static void menu_key(uint8_t code)
{
    static const uint8_t sequence[] = {KEY_1, KEY_3, KEY_3, KEY_7};

    if (code == sequence[shack_position]) {
        if (++shack_position == sizeof sequence) {
            shack_position = 0;
            view = VIEW_SHACK;
            shack_start();
        }
        return;
    }
    shack_position = code == KEY_1; /* a fresh start even after a mistyped digit */
    switch (code) {
    case KEY_TX:
        open_pages(transmitter_pages, PAGE_COUNT(transmitter_pages));
        break;
    case KEY_RX:
        open_pages(receiver_pages, PAGE_COUNT(receiver_pages));
        break;
    case KEY_DUPLEX:
        open_pages(duplex_pages, PAGE_COUNT(duplex_pages));
        break;
    case KEY_TONES:
        open_pages(audio_pages, PAGE_COUNT(audio_pages));
        break;
    case KEY_BAR_CHART:
        draw_params_1();
        break;
    case KEY_SCOPE:
        selftest_start(0);
        break;
    case KEY_HOLD_DISPLAY:
        close_help();
        break;
    default:
        break;
    }
}

static void text_key(uint8_t code)
{
    if (code == KEY_HOLD_DISPLAY) {
        draw_menu();
    } else if (code == KEY_SCOPE && page_count > 1u) {
        page_index = (uint8_t)((page_index + 1u) % page_count);
        draw_text_page();
    }
}

static void params_toggle(uint16_t address)
{
    param_toggle(address);
    draw_params_values();
}

static void params_1_key(uint8_t code)
{
    switch (code) {
    case KEY_TX:
        selftest_start(1);
        break;
    case KEY_HELP:
        access_position = 1;
        break;
    case KEY_RX:
        if (!param_get(PARAM_NO_EMF_CHOICE))
            params_toggle(PARAM_LEVEL_EMF);
        break;
    case KEY_DUPLEX:
        param_next_store_state();
        draw_params_values();
        break;
    case KEY_TONES:
        params_toggle(PARAM_COUNTER_FINE);
        break;
    case KEY_BAR_CHART:
        params_toggle(PARAM_SN_DEFAULT);
        break;
    case KEY_SCOPE:
        draw_params_2();
        break;
    case KEY_HOLD_DISPLAY:
        draw_menu();
        break;
    default:
        break;
    }
}

/* Tenths of a dB from the text typed; -1 if it makes no sense. */
static int16_t atten_entry_value(void)
{
    uint32_t tenths = 0;
    uint8_t seen_point = 0;
    uint8_t decimals = 0;

    if (!atten_entry_len)
        return -1;
    for (uint8_t i = 0; i < atten_entry_len; i++) {
        if (atten_entry[i] == '.') {
            if (seen_point)
                return -1;
            seen_point = 1;
        } else if (!decimals) {
            tenths = tenths * 10u + (uint8_t)(atten_entry[i] - '0');
            decimals = seen_point;
        }
    }
    if (!decimals)
        tenths *= 10u;
    return tenths > LEVEL_EXTERNAL_MAX ? -1 : (int16_t)tenths;
}

static void cancel_atten_entry(void);

static void show_atten_entry(void)
{
    atten_entry[atten_entry_len] = 0;
    print_value(atten_entry_row, atten_entry);
    for (uint8_t col = PARAM_VALUE_COL; col < PARAM_VALUE_COL + PARAM_VALUE_WIDTH; col++)
        screen_put(col, (uint8_t)(atten_entry_row + 1u), ' ');
    screen_put((uint8_t)(PARAM_VALUE_COL + atten_entry_len), (uint8_t)(atten_entry_row + 1u), SCREEN_CURSOR);
}

static void begin_atten_entry(uint8_t row)
{
    if (atten_entry_row)
        cancel_atten_entry();
    atten_entry_row = row;
    atten_entry_len = 0;
    atten_knob_used = 0;
    show_atten_entry();
}

/* Ends the entry; what was typed or set with the knob without dB is dropped. */
static void cancel_atten_entry(void)
{
    atten_knob_used = 0;
    for (uint8_t col = PARAM_VALUE_COL; col < PARAM_VALUE_COL + PARAM_VALUE_WIDTH; col++)
        screen_put(col, (uint8_t)(atten_entry_row + 1u), ' ');
    atten_entry_row = 0;
    draw_params_values();
}

static int8_t atten_entry_char(uint8_t code)
{
    int8_t digit = keys_digit(code);

    if (digit >= 0)
        return (int8_t)('0' + digit);
    return code == KEY_POINT ? '.' : 0;
}

/* Returns non-zero if the key belonged to the entry. */
static uint8_t atten_entry_key(uint8_t code)
{
    int8_t c = atten_entry_char(code);

    if (c) {
        if (atten_entry_len < ATTEN_ENTRY_MAX) {
            atten_knob_used = 0; /* typing replaces what the knob set */
            atten_entry[atten_entry_len++] = (char)c;
            show_atten_entry();
        }
        return 1;
    }
    if (code == KEY_DELETE) {
        if (atten_entry_len) {
            atten_entry_len--;
            show_atten_entry();
        }
        return 1;
    }
    if (code == KEY_DB || code == KEY_DBM) { /* either unit key ends the value */
        int16_t value = atten_entry_value();

        if (!atten_entry_len && atten_knob_used) {
            if (atten_knob_value != attenuator_at(atten_entry_row)) /* else the bytes stay, the original's form too */
                store_attenuator_at(atten_entry_row, atten_knob_value);
            cancel_atten_entry();
            return 1;
        }
        if (value >= 0 && value <= attenuator_max_at(atten_entry_row)) {
            store_attenuator_at(atten_entry_row, value);
            cancel_atten_entry();
        }
        return 1;
    }
    return 0;
}

static void params_2_key(uint8_t code)
{
    if (atten_entry_row && atten_entry_key(code))
        return;
    switch (code) {
    case KEY_RX:
        params_toggle(PARAM_AF_600_OHM);
        break;
    case KEY_DUPLEX:
        begin_atten_entry(AF_ATTEN_ROW);
        break;
    case KEY_TONES:
        begin_atten_entry(EXT_ROW_N);
        break;
    case KEY_BAR_CHART:
        begin_atten_entry(EXT_ROW_BNC);
        break;
    case KEY_SCOPE:
        draw_params_1();
        break;
    case KEY_HOLD_DISPLAY:
        draw_menu();
        break;
    default:
        break;
    }
}

/*
 * While an attenuator is being set, the first step of the knob shows the value stored
 * and each further step changes it by 1 dB, within 0 (off) to 40 dB (30 dB after AF GEN). As
 * a typed value, it is stored with dB or dBm.
 */
void help_knob(int32_t steps)
{
    int8_t direction = steps < 0 ? -1 : 1;
    uint32_t count = steps < 0 ? (uint32_t)-steps : (uint32_t)steps;

    if (view != VIEW_PARAMS_2 || !atten_entry_row || service_active() || selftest_active())
        return;
    if (!atten_knob_used) {
        atten_knob_value = attenuator_at(atten_entry_row);
        atten_knob_used = 1;
        count--;
    }
    for (; count; count--) {
        atten_knob_value = (int16_t)(atten_knob_value + direction * ATTEN_KNOB_STEP);
        if (atten_knob_value < 0)
            atten_knob_value = 0;
        else if (atten_knob_value > attenuator_max_at(atten_entry_row))
            atten_knob_value = attenuator_max_at(atten_entry_row);
    }
    atten_entry_len = 0;
    print_attenuation(atten_entry_row, atten_knob_value);
}

void help_open(void)
{
    draw_menu();
}

void help_redraw(void)
{
    if (service_active()) {
        service_redraw();
        return;
    }
    if (selftest_active()) {
        selftest_redraw();
        return;
    }
    switch (view) {
    case VIEW_MENU:
        draw_menu();
        break;
    case VIEW_SHACK:
        shack_redraw();
        break;
    case VIEW_TEXT:
        draw_text_page();
        break;
    case VIEW_PARAMS_1:
        draw_params_1();
        break;
    case VIEW_PARAMS_2:
        draw_params_2();
        break;
    default:
        break;
    }
}

uint8_t help_active(void)
{
    return view != VIEW_CLOSED;
}

void help_close(void)
{
    shack_stop();
    selftest_stop();
    service_close();
    view = VIEW_CLOSED;
    access_position = 0;
    atten_entry_row = 0;
}

void help_selftest_closed(uint8_t single_step)
{
    if (single_step)
        draw_params_1();
    else
        draw_menu();
}

/* The calibration data menu is behind a short key sequence, so it is not opened by accident. */
static uint8_t access_key(uint8_t code)
{
    static const uint8_t sequence[ACCESS_KEYS] = {KEY_2, KEY_9, KEY_5};

    if (!access_position)
        return 0;
    if (code != sequence[access_position - 1u]) {
        access_position = 0;
        return 1;
    }
    if (++access_position > ACCESS_KEYS) {
        access_position = 0;
        service_open();
    }
    return 1;
}

void help_service_closed(void)
{
    draw_params_1();
}

void help_key(uint8_t code)
{
    if (service_active()) {
        service_key(code);
        return;
    }
    if (selftest_active()) {
        selftest_key(code);
        return;
    }
    if (view == VIEW_PARAMS_1 && access_key(code))
        return;
    switch (view) {
    case VIEW_MENU:
        menu_key(code);
        break;
    case VIEW_SHACK:
        shack_stop();
        if (code == KEY_SCOPE_REPEAT)
            shack_start();
        else
            draw_menu();
        break;
    case VIEW_TEXT:
        text_key(code);
        break;
    case VIEW_PARAMS_1:
        params_1_key(code);
        break;
    case VIEW_PARAMS_2:
        params_2_key(code);
        break;
    default:
        break;
    }
}
