#include "app.h"

#include <math.h>
#include <string.h>

#include "afcounter.h"
#include "bargraph.h"
#include "control.h"
#include "format.h"
#include "gpib.h"
#include "ham.h"
#include "help.h"
#include "hal.h"
#include "keys.h"
#include "leds.h"
#include "params.h"
#include "level.h"
#include "meter.h"
#include "modulation.h"
#include "overload.h"
#include "scope.h"
#include "settings.h"
#include "shack.h"
#include "screen.h"
#include "selftest.h"
#include "sensitivity.h"
#include "readings.h"
#include "regmenu.h"
#include "response.h"
#include "rfcounter.h"
#include "synth.h"
#include "tones.h"
#include "tx.h"

#define VALUE_COL 11
#define VALUE_WIDTH 13
#define INC_COL 24
#define INC_VALUE_COL 28
#define INC_VALUE_WIDTH 12
#define BAND_WIDTH 4        /* the amateur band below the generator frequency */
#define S_UNITS_WIDTH 10    /* the level in S units below the level */
#define SINAD_ENTRY_SIZE 5  /* a target SINAD or S/N, typed over the reading */
/* The box of the sensitivity search, between the two bar charts: a title and up to four lines,
 * with a blank row between two lines as in the upper part of the screen. */
#define SENS_BOX_LEFT 11
#define SENS_BOX_RIGHT 26   /* a blank column before it: the edge is drawn at the left of its cell */
#define SENS_BOX_TOP 18     /* below the bar chart titles */
#define SENS_BOX_BOTTOM 30
#define SENS_TEXT_COL 12
#define SENS_TEXT_WIDTH 13
#define SENS_TITLE_ROW 20
#define SENS_FIRST_LINE_ROW 22
#define SENS_LINES 4
#define OFF_COL 20
#define AF_VALUE_WIDTH 12
#define SINAD_VALUE_WIDTH 9
#define AF_FREQ_LABEL_COL 23
#define AF_FREQ_VALUE_COL 29
#define AF_FREQ_VALUE_WIDTH 11
#define FILTER_LABEL_COL 21
#define FILTER_VALUE_COL 28
#define FILTER_VALUE_WIDTH 10
#define COUPLING_COL 29
#define COUPLING_ROW 15
#define SECOND_READING_ROW 13
#define SECOND_LABEL_COL 4
#define SECOND_LABEL_LAST_COL 9
#define SECOND_BAR_FIRST_COL 3
#define SECOND_BAR_LAST_COL 10
#define BAR_FIRST_ROW 17
#define BAR_LAST_ROW 31
#define LOWER_AREA_FIRST_ROW 15
#define LOWER_AREA_LAST_ROW 31
#define HOLD_TEXT_COL 36
#define HOLD_TEXT_ROW 22
#define HOLD_OFF_ROW 23
#define HOLD_BOX_FIRST_ROW 24
#define HOLD_BOX_LAST_ROW 26
#define PROMPT_COL 0
#define PROMPT_ROW 0
#define HANG_ROW 10 /* empty in the receiver test */
#define PROMPT_DIGITS_COL_STORE 5
#define PROMPT_DIGITS_COL_RECALL 6
#define PROMPT_CLEAR_WIDTH 10
#define ENTRY_SIZE 13
#define UNIT_SIZE 4

#define RF_FREQ_MIN 40000L       /* 0.4 MHz, in 10 Hz units */
#define RF_FREQ_MAX 100000000L   /* 1000 MHz */
#define RF_FREQ_FINE_LIMIT 53000000L /* 530 MHz: the resolution is 50 Hz below, 100 Hz from here */

/* Level limits in 0.1 dB units, depending on the selected RF socket. */
#define DUPLEX_LEVEL_MIN_TWO_PORT (-1200)
#define DUPLEX_LEVEL_MAX_TWO_PORT (-400)
#define DUPLEX_LEVEL_MIN_ONE_PORT (-1400)
#define DUPLEX_LEVEL_MAX_ONE_PORT (-800)
#define AUDIO_VALUE_COL 13u
#define AUDIO_SECOND_LABEL_COL 6u
#define AUDIO_TITLE_COL 15u
#define AUDIO_VOLTS_LABEL_COL 3u
#define AUDIO_AF_FREQ_LABEL_COL 24u
#define AUDIO_FILTER_ROW 8u
#define SAT_FREQ_DEFAULT 1500u  /* 150 Hz in 0.1 Hz */
#define SAT_LEVEL_DEFAULT 5000u /* 500 Hz of deviation in 0.1 Hz */
#define MOD_MARK_COL 20u
#define MOD_MARK_ROW 6u
#define DUPLEX_MOD_MARK_COL 16u
#define DUPLEX_MOD_MARK_ROW 7u
#define MOD_MARK_WIDTH 3u
#define EXT_MARK_COL 0u
#define EXT_MARK_ROW 4u
#define EXT_MARK_WIDTH 3u
#define SIDEBAND_OFFSET 100 /* 1 kHz in 10 Hz units: the generator's distance from the frequency shown */
#define DUPLEX_EXT_MARK_COL_RX 1u
#define DUPLEX_EXT_MARK_COL_TX 24u
#define DUPLEX_EXT_MARK_ROW 16u
#define RF_ATTENUATION_MAX 1200 /* 0.1 dB: the generator's own range below 0 dBm */
#define RF_LEVEL_INC_MAX 1200
#define VOLTS_AT_0DBM 0.2236068 /* potential difference at 0 dBm into 50 ohms */
#define EMF_DB 6.0206           /* an EMF is twice the potential difference */
#define EMF_LEVEL_SHIFT 200     /* 0.1 dB: for a voltage outside the range after a change between the two */
#define VOLTS_MV_LIMIT 0.3 /* below this the reading is shown in mV */
#define LEVEL_TYPE_COL 20
#define DUPLEX_INPUT_TWO_PORT 1u
#define DUPLEX_INPUT_ONE_PORT 2u
#define DUPLEX_VALUE_COL 7u
#define DUPLEX_COLON_COL 5u
#define DUPLEX_HEADING_LAST_UNDERLINE_COL 4u
#define DUPLEX_VALUE_WIDTH 12u
#define DUPLEX_ROW_FREQ 3u
#define DUPLEX_ROW_LEVEL 5u
#define DUPLEX_ROW_MOD_FREQ 7u
#define DUPLEX_ROW_MOD_LEVEL 9u
#define DUPLEX_ROW_AUDIO 11u
#define DUPLEX_OFF_COL 16u
#define DUPLEX_AC_COL 13u
#define DUPLEX_AC_ROW 15u
#define DUPLEX_FIXED_MOD_FREQ 10000u
#define PRINT_BOX_POSITION 7u
#define PRINT_BOX_WIDTH 3u
#define PRINT_BOX_FIRST_COL 34u
#define PRINT_TEXT_COL 35u
#define PRINT_TEXT_ROW 29u
#define NOVRAM_START 0xEC00u          /* the settings survive here while the power is off */
#define CONTROL_NOVRAM_RECALL 0x04u   /* a low pulse copies the NOVRAM's stored copy into its RAM */
#define SLOT_LAST_SESSION 0u
#define VOLTAGE_DIGITS_LIMIT 10000u /* four significant digits */
#define RF_INC_MHZ_FROM 100000L /* 1 MHz, in 10 Hz units */

/* Modulation limits and steps, frequencies and deviation in 0.1 Hz. */
#define MOD_FREQ_MIN 200L
#define MOD_FREQ_MAX 200000L
#define MOD_FREQ_FINE_LIMIT 32768L /* the knob step is 1 Hz from here */
#define DEV_MAX_EXCLUSIVE 255000L  /* 25.5 kHz */
#define DEV_COARSE_ABOVE 63750L    /* 6.375 kHz */
#define DEV_STEP_FINE 250L         /* 25 Hz */
#define DEV_STEP_COARSE 1000L      /* 100 Hz */
#define DEV_MAX_VALUE 254000L      /* the largest value accepted after rounding */
#define AM_MAX_EXCLUSIVE 995L      /* 99.5 %, in 0.1 % */
#define AM_MAX_PERCENT 99
#define PRESET_MOD_FREQ 10000u      /* 1 kHz, in 0.1 Hz: the SINAD notch frequency */
#define PRESET_FM_DEVIATION 35000u  /* 3.5 kHz, in 0.1 Hz */
#define PRESET_AM_PERCENT 50u
#define PRESET_PM_DEPTH 35000u      /* 3.5 rad: at 1 kHz the same peak deviation as the FM preset */

/* Bar charts of the receiver test screen. */
#define BAR_TITLE_ROW 17
#define SINAD_BAR_TITLE_COL 4
#define SINAD_BAR_COL 6
#define SINAD_BAR_SCALE_COL 3
#define SINAD_BAR_UNIT_COL 8
#define VOLTS_BAR_TITLE_COL 26
#define VOLTS_BAR_COL 29
#define VOLTS_BAR_SCALE_COL 26
#define VOLTS_BAR_UNIT_COL 31
typedef struct {
    uint8_t value_col, second_label_col, second_bar_first_col, second_bar_last_col;
    uint8_t sinad_title_col, sinad_bar_col, sinad_scale_col, sinad_unit_col;
    uint8_t volts_title_col, volts_bar_col, volts_scale_col, volts_unit_col;
} rx_layout;

static const rx_layout receiver_layout = {
    VALUE_COL, SECOND_LABEL_COL, SECOND_BAR_FIRST_COL, SECOND_BAR_LAST_COL,
    SINAD_BAR_TITLE_COL, SINAD_BAR_COL, SINAD_BAR_SCALE_COL, SINAD_BAR_UNIT_COL,
    VOLTS_BAR_TITLE_COL, VOLTS_BAR_COL, VOLTS_BAR_SCALE_COL, VOLTS_BAR_UNIT_COL,
};
static const rx_layout duplex_layout = {7, 0, 1, 8, 2, 4, 1, 6, 10, 13, 10, 15};
static const rx_layout audio_layout = {
    AUDIO_VALUE_COL, AUDIO_SECOND_LABEL_COL, SECOND_BAR_FIRST_COL, SECOND_BAR_LAST_COL,
    SINAD_BAR_TITLE_COL, SINAD_BAR_COL, SINAD_BAR_SCALE_COL, SINAD_BAR_UNIT_COL,
    VOLTS_BAR_TITLE_COL, VOLTS_BAR_COL, VOLTS_BAR_SCALE_COL, VOLTS_BAR_UNIT_COL,
};
static const rx_layout *layout = &receiver_layout;

#define VOLTS_BAR_INITIAL_SCALE 10 /* above the highest scale, so the first reading draws the labels */

typedef enum { FIELD_NONE, FIELD_FREQ, FIELD_LEVEL } field_t;
/* GROUP_SINAD: the SINAD or S/N reading, marked for a target of the sensitivity search. */
typedef enum { GROUP_NONE, GROUP_RF, GROUP_MOD, GROUP_SINAD, GROUP_AF, GROUP_TX } group_t;

typedef struct {
    int32_t rf_freq;      /* 10 Hz units; always one that the generator can make */
    int8_t rf_freq_rest;  /* what rounding to that left out, for the next step */
    int16_t rf_level;     /* 0.1 dBm */
    int32_t rf_freq_inc;  /* 10 Hz units, 0 = not set */
    char rf_freq_inc_text[ENTRY_SIZE + UNIT_SIZE];
    int16_t rf_level_inc; /* 0.1 dB, 0 = not set */
    uint8_t level_unit;   /* LEVEL_UNIT_DBM, or the voltage unit it was entered in */
    double level_volts;   /* voltage as entered */
    int16_t level_offset; /* 0.1 dB, from the knob and the step keys, on top of level_volts */
    uint8_t level_emf;    /* PD or EMF, as level_volts was last turned into rf_level */
    uint8_t s_units_shown; /* the level in S units below it, from an S step until a level is typed */
    uint8_t sideband;     /* SIDEBAND_*: AM at 0 % with the generator 1 kHz off rf_freq */
    int32_t mod_freq_inc; /* 0.1 Hz, 0 = not set */
    char mod_freq_inc_text[ENTRY_SIZE + UNIT_SIZE];
    int32_t mod_level_inc; /* 0.1 Hz of deviation, 0.0001 rad or percent, 0 = not set */
    uint8_t mod_level_inc_am;
    uint8_t mod_level_inc_pm;
    uint8_t settings_changed;
    uint8_t duplex;
    uint8_t one_port;
    uint8_t bnc_selected;

    modulation_state mod;
    char mod_freq_text[ENTRY_SIZE + UNIT_SIZE]; /* as typed, while the field stays selected */

    group_t group;
    field_t field;
    uint8_t entering_inc;
    char entry[ENTRY_SIZE];
    uint8_t entry_len;

    af_filter filter;
    uint8_t ac_coupled;
    uint8_t scope_shown;
    uint8_t held;
    uint8_t audio;
    measure_mode mode_before_audio;
    af_filter audio_filter;      /* of AUDIO TEST; while it runs, those of the receiver test */
    uint8_t audio_ac_coupled;
    uint8_t transmit;

    uint8_t prompt;       /* 0 none, otherwise the key that asked for a slot number */
    uint8_t prompt_digits;
    uint8_t prompt_cursor, prompt_cursor_col;
    uint8_t prompt_value;
} app_state;

static app_state app;
/* DUPLEX keeps settings of its own, and the receiver test finds its own again afterwards. */
static app_state duplex_state, receiver_state;

/* What was in the NOVRAM at power-on, for RECALL 00; survives a GPIB device clear. */
static uint8_t last_session[SETTINGS_IMAGE_SIZE];

static bargraph sinad_bar, volts_bar;

static uint8_t sens_box_shown;

/* Settings from GPIB that wait until HELP or TONES closes, as in the original. */
static instrument_settings pending_settings;
static uint8_t settings_pending;

/* The entry cursor of the receiver test, while it is on the screen. */
static struct {
    uint8_t col, row, shown;
} cursor;

/* A new screen for the mode: the cursor is gone with the rest. */
static void clear_screen(void)
{
    screen_clear();
    cursor.shown = 0;
}

static uint8_t front_panel_key; /* the key being handled comes from the front panel, not GPIB */

static void entry_clear(void)
{
    app.entry_len = 0;
    app.entry[0] = 0;
}

/*
 * Not in the original: in an SSB test the frequency shown is the one the receiver is set to, and
 * the generator sits 1 kHz above it for USB or below it for LSB. The receiver then gives a 1 kHz
 * tone, which the SINAD notch takes.
 */
static int32_t sideband_offset(uint8_t sideband)
{
    return sideband == SIDEBAND_USB ? SIDEBAND_OFFSET : (sideband == SIDEBAND_LSB ? -SIDEBAND_OFFSET : 0);
}

static void output_rf_freq(void)
{
    synth_set_frequency(app.rf_freq + sideband_offset(app.sideband));
}

/* The generator's resolution, in 10 Hz units. */
static int32_t rf_freq_resolution(int32_t freq)
{
    return freq < RF_FREQ_FINE_LIMIT ? 5 : 10;
}

/* Sets the nearest frequency that the generator can make. Steps such as 6.25 kHz still add up above 530 MHz, because
 * the next one takes the rest into account. */
static void set_rf_freq(int32_t exact)
{
    int32_t resolution = rf_freq_resolution(exact);

    app.rf_freq = (exact + resolution / 2) / resolution * resolution;
    app.rf_freq_rest = (int8_t)(exact - app.rf_freq);
}

/* Whether a frequency can be shown with this sideband: the generator must be in its range too. */
static uint8_t rf_freq_fits(int32_t freq, uint8_t sideband)
{
    int32_t generator = freq + sideband_offset(sideband);

    return freq >= RF_FREQ_MIN && freq <= RF_FREQ_MAX && generator >= RF_FREQ_MIN && generator <= RF_FREQ_MAX;
}

/* The SSB test lasts while the modulation is the one it set: AM at 0 % and 1 kHz, no sub-audible
 * tone. It may be switched off. DUPLEX has none; the audio test keeps the receiver test's. */
static uint8_t sideband_kept(void)
{
    return !app.duplex && app.mod.am && app.mod.am_percent == 0 && app.mod.freq == PRESET_MOD_FREQ
           && !app.mod.sat_on;
}

/* Every change of the generator's modulation goes through here, which ends an SSB test that no
 * longer fits. */
static void apply_modulation(void)
{
    modulation_apply(&app.mod);
    if (app.sideband != SIDEBAND_NONE && !sideband_kept()) {
        app.sideband = SIDEBAND_NONE;
        output_rf_freq();
    }
}

static const char *sideband_name(uint8_t sideband)
{
    return sideband == SIDEBAND_USB ? "USB" : (sideband == SIDEBAND_LSB ? "LSB" : "");
}

static void gate_modulation(uint8_t enable);
static void limit_rf_level(void);
static void output_rf_level(void);
static uint8_t entry_shown_in(group_t group, field_t field);
static void draw_second_label(void);
static void redraw_duplex(void);
static void draw_af_frequency(void);

static void clear_area(uint8_t first_col, uint8_t last_col, uint8_t first_row, uint8_t last_row)
{
    for (uint8_t row = first_row; row <= last_row; row++)
        for (uint8_t col = first_col; col <= last_col; col++)
            screen_put(col, row, ' ');
}

static void init_sinad_bar(const char *title, uint8_t first_scale, uint8_t last_scale)
{
    screen_print(layout->sinad_title_col, BAR_TITLE_ROW, title);
    bargraph_init(&sinad_bar, layout->sinad_bar_col, (uint8_t)(layout->sinad_bar_col + 1u), layout->sinad_scale_col,
                  layout->sinad_unit_col, first_scale, last_scale, 0);
}

static void draw_second_bar(void)
{
    clear_area(layout->second_bar_first_col, layout->second_bar_last_col, BAR_FIRST_ROW, BAR_LAST_ROW);

    switch (meter_mode()) {
    case MEASURE_SINAD:
        init_sinad_bar("SINAD", BAR_SCALE_18, BAR_SCALE_50);
        break;
    case MEASURE_SN:
        init_sinad_bar("  S/N", BAR_SCALE_30, BAR_SCALE_100);
        break;
    case MEASURE_DISTORTION:
        init_sinad_bar("DISTN", BAR_SCALE_10, BAR_SCALE_30);
        break;
    case MEASURE_DBV:
        break;
    }
}

static void draw_bar_charts(void)
{
    draw_second_bar();
    screen_print(layout->volts_title_col, BAR_TITLE_ROW, "AF VOLTS");
    bargraph_init(&volts_bar, layout->volts_bar_col, (uint8_t)(layout->volts_bar_col + 1u), layout->volts_scale_col,
                  layout->volts_unit_col, BAR_SCALE_100M, BAR_SCALE_100, VOLTS_BAR_INITIAL_SCALE);
}

/* At power-on and on device clear. */
static void leave_audio_if_active(void);
static void leave_duplex(void);
static void leave_transmit_if_active(void);

/* At power-on and on a device clear, which can come in any mode and menu. */
void app_init(void)
{
    screen_reset();
    help_close();
    leave_audio_if_active();
    leave_duplex();
    leave_transmit_if_active();
    settings_pending = 0;
    set_rf_freq(30000000L);
    app.rf_level = -1000;
    app.rf_freq_inc = 0;
    app.rf_freq_inc_text[0] = 0;
    app.rf_level_inc = 0;
    app.level_unit = LEVEL_UNIT_DBM;
    app.level_volts = 0.0;
    app.level_offset = 0;
    app.level_emf = hal_read(PARAM_LEVEL_EMF) != 0;
    app.s_units_shown = 0;
    app.sideband = SIDEBAND_NONE;
    app.mod_freq_inc = 0;
    app.mod_freq_inc_text[0] = 0;
    app.mod_level_inc = 0;
    app.mod_level_inc_am = 0;
    app.mod_level_inc_pm = 0;
    app.settings_changed = 1;
    app.duplex = 0;
    app.one_port = 0;
    layout = &receiver_layout;
    level_load_external_attenuators();
    tones_init();
    app.mod.sat_on = 0;
    app.mod.sat_freq = SAT_FREQ_DEFAULT;
    app.mod.sat_level = SAT_LEVEL_DEFAULT;
    app.bnc_selected = 0;
    app.mod.freq = 10000;
    app.mod.deviation = 15000;
    app.mod.am_percent = 0;
    app.mod.am = 0;
    app.mod.pm = 0;
    app.mod.off = 0;
    app.mod_freq_text[0] = 0;
    app.group = GROUP_NONE;
    app.field = FIELD_NONE;
    app.entering_inc = 0;
    app.filter = app.audio_filter = AF_FILTER_BAND_PASS;
    app.ac_coupled = app.audio_ac_coupled = 1;
    app.scope_shown = 0;
    app.held = 0;
    app.transmit = 0;
    app.prompt = 0;
    entry_clear();
    sens_stop();
    sens_box_shown = 0;
    clear_screen();
    readings_clear();
    level_entered(); /* no hysteresis from the level before a device clear */
    output_rf_level();
    synth_init(); /* after the level, since the frequency is undefined meanwhile */
    output_rf_freq();
    modulation_init();
    apply_modulation();
    meter_init();
    meter_set_mode((param_get(PARAM_SN_DEFAULT) & 1u) ? MEASURE_SN : MEASURE_SINAD);
    meter_set_mod_gate(gate_modulation);
    rfcounter_init();
    afcounter_init();
    tx_init();
    scope_init();
    draw_bar_charts();
    app_redraw();
    draw_af_frequency();
    tx_publish_settings();
    gpib_init();
    duplex_state = app;
    duplex_state.bnc_selected = 1;
}

static void draw_readings(void);
static void poll_sensitivity(void);
static void end_sensitivity(void);

/* Switches the modulation for the S/N measurement without changing the user's setting. Calling tones that
 * repeat keep the oscillator to themselves. */
static void gate_modulation(uint8_t enable)
{
    modulation_state state = app.mod;

    if (tones_continuous())
        return;
    state.off = (uint8_t)(app.mod.off || !enable);
    modulation_apply(&state);
}
static void draw_mod_mark(void);

static void capture_settings(instrument_settings *s);

/* The NOVRAM keeps a copy over a power failure without the firmware's help. */
static void save_live_settings(void)
{
    instrument_settings settings;
    uint8_t image[SETTINGS_IMAGE_SIZE];

    capture_settings(&settings);
    settings_to_image(&settings, image);
    for (uint8_t i = 0; i < SETTINGS_IMAGE_SIZE; i++)
        hal_write((uint16_t)(NOVRAM_START + i), image[i]);
    app.settings_changed = 0;
}

/* 1 AM, 2 FM, 3 PM, as in the stored settings. */
static uint8_t generator_mod_kind(void)
{
    return app.mod.am ? 1u : (app.mod.pm ? 3u : 2u);
}

/* The LEDs show the modulation kind and the RF socket of the current mode. */
static void update_leds(void)
{
    static const uint8_t mod_leds[] = {0, LED_AM, LED_FM, LED_PM}; /* by kind: 1 AM, 2 FM, 3 PM */
    uint8_t generator = mod_leds[generator_mod_kind()];

    if (selftest_active()) {
        leds_set(LEDS_ALL, LEDS_ALL);
    } else if (app.duplex) {
        /* The transmitter half follows the generator's modulation kind. */
        leds_set(LEDS_ALL, (uint8_t)(generator | LED_N | (app.one_port ? 0u : LED_BNC)));
    } else if (app.transmit) {
        uint8_t kind = tx_mod_kind();
        leds_set(LEDS_ALL, (uint8_t)((kind < sizeof mod_leds ? mod_leds[kind] : 0u) |
                                     (tx_input_select() ? LED_N : LED_BNC)));
    } else if (app.audio) {
        leds_set(LEDS_ALL, app.bnc_selected ? LED_BNC : LED_N);
    } else {
        leds_set(LEDS_ALL, (uint8_t)(generator | (app.bnc_selected ? LED_BNC : LED_N)));
    }
}

void app_poll(void)
{
    update_leds();
    if (overload_poll()) {
        shack_stop();
        return;
    }
    gpib_poll();
    tones_poll();
    if (help_active()) {
        shack_poll();
        selftest_poll();
        regmenu_poll();
        return;
    }
    if (tones_active())
        return;
    if (app.settings_changed)
        save_live_settings();
    if (app.duplex) {
        meter_set_silent(0); /* the counter belongs to the transmitter */
        if (tx_duplex_poll(!app.held) && !app.held)
            draw_readings();
        return;
    }
    if (app.transmit) {
        tx_poll(!app.held);
        return;
    }

    /* With the scope on, its scale sets the sensitivity of the counter: no edges prove nothing then. */
    meter_set_silent(!app.scope_shown && !afcounter_outdated() && afcounter_hz() == 0.0);
    uint8_t new_readings = meter_poll();
    uint8_t new_frequency = afcounter_poll();

    if (app.held)
        return;
    if (new_readings) {
        draw_readings();
        if (sens_phase_now() != SENS_OFF)
            poll_sensitivity();
    }
    if (new_frequency)
        draw_af_frequency();
}

static void format_rf_value(char *out, int32_t value)
{
    if (value >= RF_FREQ_MAX) {
        out = put_fixed(out, (uint32_t)(value / 10), 4);
    } else if (value < 100000L) {
        *out++ = '.';
        out = put_fixed(out, (uint32_t)value, 0);
    } else {
        out = put_fixed(out, (uint32_t)value, 5);
    }
    put_text(out, "MHz");
}

static void format_rf_freq(char *out)
{
    format_rf_value(out, app.rf_freq);
}

static int16_t level_min(void)
{
    int16_t external = level_external_attenuator(app.bnc_selected);

    if (app.duplex)
        return (int16_t)((app.one_port ? DUPLEX_LEVEL_MIN_ONE_PORT : DUPLEX_LEVEL_MIN_TWO_PORT) - external);
    return (int16_t)(-RF_ATTENUATION_MAX - level_socket_loss(app.bnc_selected));
}

static int16_t level_max(void)
{
    int16_t external = level_external_attenuator(app.bnc_selected);

    if (app.duplex)
        return (int16_t)((app.one_port ? DUPLEX_LEVEL_MAX_ONE_PORT : DUPLEX_LEVEL_MAX_TWO_PORT) - external);
    return (int16_t)-level_socket_loss(app.bnc_selected);
}

static void clear_freq_incs(void);
static void clear_level_incs(void);

/* Far below and far above every level range, for a voltage that cannot be a level. */
#define LEVEL_TOO_LOW INT16_MIN
#define LEVEL_TOO_HIGH INT16_MAX
#define VOLTS_LIMIT 1000.0

static int32_t tenths_from_volts(double volts, int16_t offset)
{
    if (volts >= VOLTS_LIMIT)
        return LEVEL_TOO_HIGH;
    if (!(volts > 0.0)) /* NaN too */
        return LEVEL_TOO_LOW;
    double dbm = 20.0 * log10(volts / VOLTS_AT_0DBM);

    if (hal_read(PARAM_LEVEL_EMF))
        dbm -= EMF_DB;
    return (int32_t)floor(dbm * 10.0 + 0.5) + offset;
}

static uint8_t level_is_voltage(void)
{
    return app.level_unit != LEVEL_UNIT_DBM;
}

static uint8_t level_in_range(int32_t tenths)
{
    return tenths >= level_min() && tenths <= level_max();
}

static void report_level_rejected(int32_t tenths)
{
    gpib_report_entry_error(tenths > level_max() ? ENTRY_ERROR_LEVEL_HIGH : ENTRY_ERROR_LEVEL_LOW);
}

static void apply_level(int32_t tenths)
{
    app.rf_level = (int16_t)tenths;
    output_rf_level();
}

/* Four significant digits. The choices are made on the rounded value, so 999.96 uV shows as 1.000mV. */
static void format_voltage(char *out, double volts)
{
    const char *unit = "uV";
    double value = volts * 1000000.0;

    if (round_scaled(value, 10.0) >= VOLTAGE_DIGITS_LIMIT) {
        unit = "mV";
        value = volts * 1000.0;
        if (round_scaled(value, 10.0) >= VOLTAGE_DIGITS_LIMIT) {
            unit = "V";
            value = volts;
        }
    }
    if (round_scaled(value, 1000.0) < VOLTAGE_DIGITS_LIMIT)
        out = put_fixed(out, round_scaled(value, 1000.0), 3);
    else if (round_scaled(value, 100.0) < VOLTAGE_DIGITS_LIMIT)
        out = put_fixed(out, round_scaled(value, 100.0), 2);
    else
        out = put_fixed(out, round_scaled(value, 10.0), 1);
    put_text(out, unit);
}

static void format_rf_level(char *out)
{
    if (level_is_voltage()) {
        format_voltage(out, app.level_volts * pow(10.0, app.level_offset / 200.0));
        return;
    }
    /* Levels in dBm are never positive. */
    if (app.rf_level < 0)
        *out++ = '-';
    out = put_fixed(out, (uint32_t)(-app.rf_level), 1);
    put_text(out, "dBm");
}

static void format_deviation(char *out, uint32_t deviation)
{
    if (deviation < 10000u)
        put_text(put_fixed(out, deviation / 10u, 0), "Hz");
    else if (deviation < 100000u)
        put_text(put_fixed(out, deviation / 10u, 3), "kHz");
    else
        put_text(put_fixed(out, deviation / 100u, 2), "kHz");
}

static void format_mod_inc(char *out)
{
    if (app.mod_level_inc_am)
        put_text(put_fixed(out, (uint32_t)app.mod_level_inc, 0), "%");
    else if (app.mod_level_inc_pm)
        put_radians(out, (uint32_t)app.mod_level_inc);
    else
        format_deviation(out, (uint32_t)app.mod_level_inc);
}

static void format_mod_level(char *out)
{
    if (app.mod.am)
        put_text(put_fixed(out, app.mod.am_percent, 0), "%");
    else if (app.mod.pm)
        put_radians(out, app.mod.deviation);
    else
        format_deviation(out, app.mod.deviation);
}


static void clear_range(uint8_t row, uint8_t first, uint8_t last)
{
    for (uint8_t col = first; col <= last; col++)
        screen_put(col, row, ' ');
}

static void print_word(uint8_t col, uint8_t row, const char *word, uint8_t reverse)
{
    if (reverse)
        screen_print_reverse(col, row, word);
    else
        screen_print(col, row, word);
}

static void draw_labels(void)
{
    uint8_t rf = app.group == GROUP_RF;
    uint8_t mod = app.group == GROUP_MOD;
    field_t field = app.prompt ? FIELD_NONE : app.field;

    /* The rows above the labels hold the top edge of reverse-field text. */
    clear_range(1, 1, 8);
    clear_range(3, 4, 8);
    clear_range(5, 1, 8);
    clear_range(7, 4, 8);
    clear_range(7, OFF_COL, OFF_COL + 2);

    print_word(1, 2, "GEN", rf);
    print_word(5, 2, "FREQ", rf && field == FIELD_FREQ);
    screen_print(9, 2, ":");
    print_word(4, 4, "LEVEL", rf && field == FIELD_LEVEL);
    screen_print(9, 4, ":");

    print_word(1, 6, "MOD", mod);
    print_word(5, 6, "FREQ", mod && field == FIELD_FREQ);
    screen_print(9, 6, ":");
    print_word(4, 8, "LEVEL", mod && field == FIELD_LEVEL);
    screen_print(9, 8, ":");
}

static uint8_t inc_entry_in(group_t group, field_t field)
{
    return app.entering_inc && !app.prompt && app.group == group && app.field == field;
}

/* The label is shown in reverse field while its increment is being entered. */
static void draw_inc_label(uint8_t row, group_t group, field_t field)
{
    clear_range((uint8_t)(row - 1u), INC_COL, INC_COL + 2);
    print_word(INC_COL, row, "INC", inc_entry_in(group, field));
    screen_print(INC_COL + 3, row, ":");
}

static uint8_t volts_in_millivolts(double volts)
{
    return volts < VOLTS_MV_LIMIT;
}

static void format_volts(char *out, double volts)
{
    if (volts_in_millivolts(volts))
        put_text(put_fixed(out, round_scaled(volts, 1000.0), 0), "mV");
    else if (volts < 10.0)
        put_text(put_fixed(out, round_scaled(volts, 1000.0), 3), "V");
    else if (volts < 100.0)
        put_text(put_fixed(out, round_scaled(volts, 100.0), 2), "V");
    else
        put_text(put_fixed(out, round_scaled(volts, 10.0), 1), "V");
}

/* While calling tones repeat, there is no noise alone to measure for S/N. */
static uint8_t second_reading_valid(void)
{
    return meter_second_valid() && !(meter_mode() == MEASURE_SN && tones_continuous());
}

/* After a change of test or of the second reading, nothing old is shown until there are results. */
static void draw_readings(void)
{
    char text[20];

    if (meter_measured()) {
        format_volts(text, meter_volts());
        print_field(layout->value_col, 11, text, app.audio ? (uint8_t)(AF_VALUE_WIDTH - 1u) : AF_VALUE_WIDTH);
        readings_set(READING_AF_LEVEL, text);
        if (!app.scope_shown)
            bargraph_update(&volts_bar, meter_volts(), volts_in_millivolts(meter_volts()) ? "mV " : "V  ");
    }
    if (meter_measured() && second_reading_valid()) {
        double value = meter_second_value();
        measure_mode mode = meter_mode();
        char *end = text;

        if (meter_no_signal()) {
            put_text(text, "NO SIGNAL");
        } else if (mode == MEASURE_DISTORTION) {
            put_text(put_fixed(text, round_scaled(value, 10.0), 1), "%");
        } else {
            uint32_t tenths = round_scaled(value < 0.0 ? -value : value, 10.0);

            if (value < 0.0 && tenths)
                *end++ = '-';
            put_text(put_fixed(end, tenths, 1),
                     mode != MEASURE_DBV ? "dB" : (meter_db_relative() ? "dBR" : (param_get(PARAM_AF_600_OHM) ? "dBm" : "dBV")));
        }
        print_field(layout->value_col, 13, entry_shown_in(GROUP_SINAD, FIELD_LEVEL) ? app.entry : text,
                    SINAD_VALUE_WIDTH);
        readings_set(READING_RX_SECOND, mode == MEASURE_DBV || meter_no_signal() ? "" : text);
        if (mode != MEASURE_DBV && !app.scope_shown)
            bargraph_update(&sinad_bar, value, mode == MEASURE_DISTORTION ? "%  " : "dB ");
    } else {
        print_field(layout->value_col, 13, entry_shown_in(GROUP_SINAD, FIELD_LEVEL) ? app.entry : "",
                    SINAD_VALUE_WIDTH);
        readings_set(READING_RX_SECOND, "");
        if (meter_mode() != MEASURE_DBV && !app.scope_shown)
            bargraph_empty(&sinad_bar);
    }
}

/* The left half of the duplex screen; the transmitter side belongs to the transmitter test. */
static void redraw_duplex(void)
{
    char text[20];
    field_t field = app.prompt ? FIELD_NONE : app.field;
    uint8_t rf = app.group == GROUP_RF, mod = app.group == GROUP_MOD;
    static uint8_t cursor_col, cursor_row, cursor_shown;

    if (cursor_shown)
        screen_put(cursor_col, cursor_row, ' ');
    cursor_shown = 0;

    clear_range(DUPLEX_ROW_FREQ - 1, 1, 4);
    clear_range(DUPLEX_ROW_LEVEL - 1, 0, 4);
    clear_range(DUPLEX_ROW_MOD_LEVEL - 1, 0, 4);
    screen_put(DUPLEX_HEADING_LAST_UNDERLINE_COL, DUPLEX_ROW_FREQ - 1, SCREEN_UNDERLINE);
    print_word(1, DUPLEX_ROW_FREQ, "FREQ", rf && field == FIELD_FREQ);
    print_word(0, DUPLEX_ROW_LEVEL, "LEVEL", rf && field == FIELD_LEVEL);
    print_word(1, DUPLEX_ROW_MOD_FREQ, "FREQ", 0);
    print_word(0, DUPLEX_ROW_MOD_LEVEL, "LEVEL", mod && field == FIELD_LEVEL);
    for (uint8_t row = DUPLEX_ROW_FREQ; row <= DUPLEX_ROW_MOD_LEVEL; row = (uint8_t)(row + 2u))
        screen_put(DUPLEX_COLON_COL, row, ':');

    if (entry_shown_in(GROUP_RF, FIELD_FREQ)) {
        print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_FREQ, app.entry, DUPLEX_VALUE_WIDTH);
        cursor_row = DUPLEX_ROW_FREQ + 1;
        cursor_shown = 1;
    } else {
        format_rf_value(text, app.rf_freq);
        print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_FREQ, text, DUPLEX_VALUE_WIDTH);
        readings_set(READING_GEN_FREQ, text);
    }
    if (entry_shown_in(GROUP_RF, FIELD_LEVEL)) {
        print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_LEVEL, app.entry, DUPLEX_VALUE_WIDTH);
        cursor_row = DUPLEX_ROW_LEVEL + 1;
        cursor_shown = 1;
    } else {
        format_rf_level(text);
        print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_LEVEL, text, DUPLEX_VALUE_WIDTH);
        readings_set(READING_GEN_LEVEL, text);
    }
    put_audio_freq(text, app.mod.freq);
    print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_MOD_FREQ, text, DUPLEX_VALUE_WIDTH);
    readings_set(READING_MOD_SET_FREQ, text);
    if (entry_shown_in(GROUP_MOD, FIELD_LEVEL)) {
        print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_MOD_LEVEL, app.entry, DUPLEX_VALUE_WIDTH);
        cursor_row = DUPLEX_ROW_MOD_LEVEL + 1;
        cursor_shown = 1;
    } else {
        format_mod_level(text);
        print_field(DUPLEX_VALUE_COL, DUPLEX_ROW_MOD_LEVEL, text, DUPLEX_VALUE_WIDTH);
        readings_set(READING_MOD_SET_LEVEL, text);
    }
    clear_range(DUPLEX_ROW_MOD_LEVEL - 1, DUPLEX_OFF_COL, DUPLEX_OFF_COL + 2);
    if (app.mod.off)
        screen_print_reverse(DUPLEX_OFF_COL, DUPLEX_ROW_MOD_LEVEL, "OFF");
    else
        clear_range(DUPLEX_ROW_MOD_LEVEL, DUPLEX_OFF_COL, DUPLEX_OFF_COL + 2);

    screen_print(0, DUPLEX_ROW_AUDIO, "AUDIO:");
    draw_second_label();
    screen_print(DUPLEX_AC_COL, DUPLEX_AC_ROW, app.ac_coupled ? "AC" : "DC");

    tx_duplex_draw(app.one_port, app.filter, app.group == GROUP_AF, app.group == GROUP_TX,
                   app.group >= GROUP_AF ? (uint8_t)app.field : 0u, app.entry, app.entry_len);

    if (cursor_shown) {
        cursor_col = (uint8_t)(DUPLEX_VALUE_COL + app.entry_len);
        screen_put(cursor_col, cursor_row, SCREEN_CURSOR);
    }
    draw_mod_mark();
    app_draw_external_attenuator(DUPLEX_EXT_MARK_COL_RX, DUPLEX_EXT_MARK_ROW, app.bnc_selected);
    app_draw_external_attenuator(DUPLEX_EXT_MARK_COL_TX, DUPLEX_EXT_MARK_ROW, 0);
}

static void draw_af_frequency(void)
{
    char text[20] = "";

    if (!afcounter_outdated())
        put_measured_freq(text, afcounter_hz());
    print_field(AF_FREQ_VALUE_COL, 11, text, AF_FREQ_VALUE_WIDTH);
    readings_set(READING_AF_FREQ, text);
    readings_set(READING_MOD_FREQ, text);
}

static uint8_t filter_row(void)
{
    return app.audio ? AUDIO_FILTER_ROW : 13u;
}

static void draw_filter(void)
{
    readings_set(READING_FILTER,
                 print_filter_name(FILTER_VALUE_COL, filter_row(), FILTER_VALUE_WIDTH, app.filter, "50kHz LP"));
}

static void select_filter(af_filter filter)
{
    app.filter = filter;
    meter_set_filter(filter);
}

/* Selects the second reading; everything except dBV needs AC coupling. */
static void select_measure(measure_mode mode)
{
    meter_set_mode(mode);
    if (mode != MEASURE_DBV && !app.ac_coupled) {
        app.ac_coupled = 1;
        meter_set_ac_coupled(1);
    }
    if (mode == MEASURE_SINAD || mode == MEASURE_DISTORTION)
        select_filter(AF_FILTER_BAND_PASS);
    if (!app.scope_shown)
        draw_second_bar();
    draw_readings(); /* empties the second one */
}

/*
 * Each test has a filter, a coupling and a modulation switch of its own, which the meter takes over when
 * the test starts. SINAD and DIST'N start with the band pass and AC then, as in the original.
 */
static void start_measuring(void)
{
    measure_mode mode = meter_mode();

    if (mode != MEASURE_DBV)
        app.ac_coupled = 1;
    if (mode == MEASURE_SINAD || mode == MEASURE_DISTORTION)
        app.filter = AF_FILTER_BAND_PASS;
    meter_set_filter(app.filter);
    meter_set_ac_coupled(app.ac_coupled);
    meter_set_mod_off(app.mod.off && !app.audio); /* AUDIO TEST measures its own tone */
}

static void show_scope(void)
{
    app.scope_shown = 1;
    scope_show(SCOPE_RX, app.ac_coupled);
}

static void show_bar_charts(void)
{
    app.scope_shown = 0;
    meter_clear_scope_limits();
    clear_area(0, SCREEN_COLS - 1, LOWER_AREA_FIRST_ROW, LOWER_AREA_LAST_ROW);
    draw_bar_charts();
}

static void toggle_hold(void)
{
    app.held = !app.held;
    if (app.held) {
        screen_print(HOLD_TEXT_COL, HOLD_TEXT_ROW, "HOLD");
        screen_print(HOLD_TEXT_COL, HOLD_OFF_ROW, "OFF");
        /* A box around the soft key's symbol. */
        screen_put(HOLD_TEXT_COL, HOLD_BOX_FIRST_ROW, SCREEN_BOX_TOP_LEFT);
        screen_put(HOLD_TEXT_COL + 1, HOLD_BOX_FIRST_ROW, SCREEN_BOX_HORIZONTAL);
        screen_put(HOLD_TEXT_COL + 2, HOLD_BOX_FIRST_ROW, SCREEN_BOX_TOP_RIGHT);
        screen_put(HOLD_TEXT_COL, HOLD_BOX_FIRST_ROW + 1, SCREEN_BOX_SIDE);
        screen_put(HOLD_TEXT_COL + 3, HOLD_BOX_FIRST_ROW + 1, SCREEN_BOX_TIP);
        screen_put(HOLD_TEXT_COL, HOLD_BOX_LAST_ROW, SCREEN_BOX_BOTTOM_LEFT);
        screen_put(HOLD_TEXT_COL + 1, HOLD_BOX_LAST_ROW, SCREEN_BOX_HORIZONTAL);
        screen_put(HOLD_TEXT_COL + 2, HOLD_BOX_LAST_ROW, SCREEN_BOX_BOTTOM_RIGHT);
        if (gpib_talk_only()) {
            screen_softkey_box(PRINT_BOX_POSITION, PRINT_BOX_WIDTH);
            screen_print(PRINT_TEXT_COL, PRINT_TEXT_ROW, "PRT");
        }
    } else {
        clear_area(HOLD_TEXT_COL, SCREEN_COLS - 1, HOLD_TEXT_ROW, HOLD_BOX_LAST_ROW);
        if (gpib_talk_only())
            clear_area(PRINT_BOX_FIRST_COL, SCREEN_COLS - 1, PRINT_TEXT_ROW - 1, PRINT_TEXT_ROW + 1);
    }
}

static uint8_t entry_shown_in(group_t group, field_t field)
{
    return app.group == group && app.field == field && app.entry_len && !app.entering_inc;
}

static void draw_second_label(void)
{
    uint8_t col = layout->second_label_col;
    uint8_t last = (uint8_t)(col + SECOND_LABEL_LAST_COL - SECOND_LABEL_COL);
    uint8_t marked = app.group == GROUP_SINAD;

    clear_range(SECOND_READING_ROW, col, last);
    if (layout == &receiver_layout)
        clear_range(SECOND_READING_ROW - 1, col, last); /* the top edge of a marked label */
    switch (meter_mode()) {
    case MEASURE_SINAD:
        print_word(col, SECOND_READING_ROW, "SINAD", marked);
        screen_print((uint8_t)(col + 5u), SECOND_READING_ROW, ":");
        break;
    case MEASURE_SN:
        /* The character set has no reverse-field slash: it stays as it is between S and N. */
        print_word((uint8_t)(col + 2u), SECOND_READING_ROW, "S/N", marked);
        screen_print((uint8_t)(col + 5u), SECOND_READING_ROW, ":");
        break;
    case MEASURE_DISTORTION:
        screen_print(col, SECOND_READING_ROW, "DISTN:");
        break;
    case MEASURE_DBV:
        break;
    }
}

/* The cell of the entry cursor is shared with the band name and the S units, so it is erased
 * before they are drawn. */
static void erase_cursor(void)
{
    if (cursor.shown)
        screen_put(cursor.col, cursor.row, ' ');
    cursor.shown = 0;
}

/* Shows where the next digit of a keypad entry goes. */
static void draw_cursor(void)
{
    erase_cursor();
    if (!app.entry_len || app.duplex)
        return;
    if (app.entering_inc) {
        cursor.col = INC_VALUE_COL;
        cursor.row = app.group == GROUP_RF ? (app.field == FIELD_LEVEL ? 5 : 3) : (app.field == FIELD_LEVEL ? 9 : 7);
    } else if (app.group == GROUP_SINAD) {
        cursor.col = VALUE_COL;
        cursor.row = SECOND_READING_ROW + 1;
    } else if (app.field == FIELD_FREQ) {
        cursor.col = VALUE_COL;
        cursor.row = app.group == GROUP_RF ? 3 : 7;
    } else {
        cursor.col = VALUE_COL;
        cursor.row = app.group == GROUP_RF ? 5 : 9;
    }
    cursor.col = (uint8_t)(cursor.col + app.entry_len);
    screen_put(cursor.col, cursor.row, SCREEN_CURSOR);
    cursor.shown = 1;
}


static void redraw_audio(void)
{
    screen_print(AUDIO_TITLE_COL, 0, "AUDIO TEST");
    for (uint8_t col = AUDIO_TITLE_COL; col < AUDIO_TITLE_COL + 10u; col++)
        screen_put(col, 1, SCREEN_UNDERLINE);
    tx_audio_draw();
    screen_print(AUDIO_VOLTS_LABEL_COL, 11, "AF VOLTS:");
    draw_second_label();
    screen_print(AUDIO_AF_FREQ_LABEL_COL, 11, "FREQ:");
    screen_print(FILTER_LABEL_COL, AUDIO_FILTER_ROW, "FILTER:");
    draw_filter();
    if (!app.scope_shown)
        screen_print(COUPLING_COL, COUPLING_ROW, app.ac_coupled ? "AC" : "DC");
}

void app_redraw(void)
{
    char text[20];

    if (app.audio) {
        redraw_audio();
        return;
    }
    if (app.duplex) {
        redraw_duplex();
        return;
    }

    erase_cursor();
    screen_print(10, 0, "RECEIVER TEST");
    for (uint8_t col = 10; col < 23; col++)
        screen_put(col, 1, SCREEN_UNDERLINE);
    draw_labels();
    app_draw_external_attenuator(EXT_MARK_COL, EXT_MARK_ROW, app.bnc_selected);

    if (entry_shown_in(GROUP_RF, FIELD_FREQ)) {
        print_field(VALUE_COL, 2, app.entry, VALUE_WIDTH);
    } else {
        format_rf_freq(text);
        print_field(VALUE_COL, 2, text, VALUE_WIDTH);
        readings_set(READING_GEN_FREQ, text);
    }
    draw_inc_label(2, GROUP_RF, FIELD_FREQ);
    print_field(INC_VALUE_COL, 2, inc_entry_in(GROUP_RF, FIELD_FREQ) ? app.entry : app.rf_freq_inc_text, INC_VALUE_WIDTH);
    /* Below the value, in the row of the entry cursor: blank while a frequency is typed. */
    {
        const char *band = ham_band_name((uint32_t)app.rf_freq);

        print_field(VALUE_COL, 3, band && !entry_shown_in(GROUP_RF, FIELD_FREQ) ? band : "", BAND_WIDTH);
    }

    if (entry_shown_in(GROUP_RF, FIELD_LEVEL)) {
        print_field(VALUE_COL, 4, app.entry, VALUE_WIDTH);
    } else {
        format_rf_level(text);
        print_field(VALUE_COL, 4, text, VALUE_WIDTH);
        readings_set(READING_GEN_LEVEL, text);
        if (level_is_voltage())
            screen_print(LEVEL_TYPE_COL, 4, hal_read(PARAM_LEVEL_EMF) ? "EMF" : "PD");
    }
    if (app.s_units_shown && !entry_shown_in(GROUP_RF, FIELD_LEVEL))
        ham_format_s(text, app.rf_level, ham_s9((uint32_t)app.rf_freq));
    else
        text[0] = 0;
    print_field(VALUE_COL, 5, text, S_UNITS_WIDTH);
    draw_inc_label(4, GROUP_RF, FIELD_LEVEL);
    if (inc_entry_in(GROUP_RF, FIELD_LEVEL)) {
        print_field(INC_VALUE_COL, 4, app.entry, INC_VALUE_WIDTH);
    } else if (app.rf_level_inc) {
        put_text(put_fixed(text, (uint32_t)app.rf_level_inc, 1), "dB");
        print_field(INC_VALUE_COL, 4, text, INC_VALUE_WIDTH);
    } else {
        print_field(INC_VALUE_COL, 4, "", INC_VALUE_WIDTH);
    }

    if (entry_shown_in(GROUP_MOD, FIELD_FREQ)) {
        print_field(VALUE_COL, 6, app.entry, VALUE_WIDTH);
    } else if (app.mod_freq_text[0] && app.group == GROUP_MOD && app.field == FIELD_FREQ) {
        print_field(VALUE_COL, 6, app.mod_freq_text, VALUE_WIDTH);
        put_audio_freq(text, app.mod.freq);
        readings_set(READING_MOD_SET_FREQ, text);
    } else {
        put_audio_freq(text, app.mod.freq);
        print_field(VALUE_COL, 6, text, VALUE_WIDTH);
        readings_set(READING_MOD_SET_FREQ, text);
    }
    draw_inc_label(6, GROUP_MOD, FIELD_FREQ);
    print_field(INC_VALUE_COL, 6, inc_entry_in(GROUP_MOD, FIELD_FREQ) ? app.entry : app.mod_freq_inc_text, INC_VALUE_WIDTH);

    if (entry_shown_in(GROUP_MOD, FIELD_LEVEL)) {
        print_field(VALUE_COL, 8, app.entry, VALUE_WIDTH);
    } else {
        format_mod_level(text);
        /* In the SSB test the sideband stands in for the 0 %; GPIB keeps reading the number. */
        print_field(VALUE_COL, 8, app.sideband != SIDEBAND_NONE ? sideband_name(app.sideband) : text, VALUE_WIDTH);
        readings_set(READING_MOD_SET_LEVEL, text);
    }
    if (app.mod.off)
        screen_print_reverse(OFF_COL, 8, "OFF");
    draw_inc_label(8, GROUP_MOD, FIELD_LEVEL);
    if (inc_entry_in(GROUP_MOD, FIELD_LEVEL)) {
        print_field(INC_VALUE_COL, 8, app.entry, INC_VALUE_WIDTH);
    } else if (app.mod_level_inc) {
        format_mod_inc(text);
        print_field(INC_VALUE_COL, 8, text, INC_VALUE_WIDTH);
    } else {
        print_field(INC_VALUE_COL, 8, "", INC_VALUE_WIDTH);
    }

    screen_print(1, 11, "AF VOLTS:");
    draw_second_label();
    if (app.group == GROUP_SINAD)
        draw_readings(); /* a typed target shows at once, not with the next reading */
    draw_cursor();
    screen_print(AF_FREQ_LABEL_COL, 11, "FREQ:");
    screen_print(FILTER_LABEL_COL, 13, "FILTER:");
    draw_filter();
    if (!app.scope_shown)
        screen_print(COUPLING_COL, COUPLING_ROW, app.ac_coupled ? "AC" : "DC");
    draw_mod_mark();
}

static void entry_add(char c)
{
    uint8_t size = app.group == GROUP_SINAD ? SINAD_ENTRY_SIZE : ENTRY_SIZE - 1;

    if (app.field == FIELD_NONE || app.entry_len >= size)
        return;
    app.entry[app.entry_len++] = c;
    app.entry[app.entry_len] = 0;
}

static uint8_t entry_value(int32_t scale, int32_t *result)
{
    return parse_entry(app.entry, app.entry_len, scale, result);
}

static void finish_rf_freq(int32_t scale, const char *unit)
{
    int32_t value;

    if (!entry_value(scale, &value))
        return;
    if (app.entering_inc) {
        if (value > RF_FREQ_MAX || value <= 0) {
            gpib_report_entry_error(value > 0 ? ENTRY_ERROR_RF_FREQ_RANGE : ENTRY_ERROR_INC_TOO_SMALL);
            return;
        }
        clear_freq_incs();
        put_text(put_text(app.rf_freq_inc_text, app.entry), unit);
        app.rf_freq_inc = value;
        app.entering_inc = 0;
        entry_clear();
    } else if (rf_freq_fits(value, app.sideband)) {
        set_rf_freq(value);
        output_rf_freq();
        entry_clear();
    } else {
        /* An out-of-range entry stays on the screen, as in the original. */
        gpib_report_entry_error(ENTRY_ERROR_RF_FREQ_RANGE);
    }
}

static void finish_rf_level(void)
{
    int32_t value;

    if (!entry_value(10, &value))
        return;
    if (level_in_range(value)) {
        app.level_unit = LEVEL_UNIT_DBM;
        app.level_offset = 0;
        app.s_units_shown = 0;
        level_entered();
        apply_level(value);
        entry_clear();
    } else {
        report_level_rejected(value);
    }
}

static void finish_rf_level_voltage(uint8_t unit, double volts_per_unit)
{
    int32_t thousandths;

    if (!entry_value(1000, &thousandths) || thousandths <= 0)
        return;
    double volts = thousandths / 1000.0 * volts_per_unit;
    int32_t tenths = tenths_from_volts(volts, 0);

    if (level_in_range(tenths)) {
        app.level_unit = unit;
        app.level_volts = volts;
        app.level_offset = 0;
        app.s_units_shown = 0;
        level_entered();
        apply_level(tenths);
        entry_clear();
    } else {
        report_level_rejected(tenths);
    }
}

/* Moves the level by a number of 0.1 dB steps; a voltage keeps its unit and collects an offset. */
static uint8_t move_rf_level(int16_t delta)
{
    int32_t tenths = (int32_t)app.rf_level + delta;

    if (!level_in_range(tenths))
        return 0;
    if (level_is_voltage())
        app.level_offset = (int16_t)(app.level_offset + delta);
    app.rf_level = (int16_t)tenths;
    return 1;
}

static void step_rf_level(int16_t delta)
{
    if (move_rf_level(delta))
        output_rf_level();
}

/* Moves a level outside its range by a fixed step, a voltage with its offset, and to the end of the range if
 * that is not enough. */
static void shift_rf_level(int16_t step)
{
    int16_t shift = app.rf_level < level_min() ? step : (app.rf_level > level_max() ? (int16_t)-step : 0);

    if (level_is_voltage())
        app.level_offset = (int16_t)(app.level_offset + shift);
    app.rf_level = (int16_t)(app.rf_level + shift);
    limit_rf_level();
}

/* A voltage is another level as EMF than as PD. The test that waits, and one with the generator parked, has
 * its level converted when it comes back. One outside the range moves by 20 dB, as in the original. */
static void convert_level(void)
{
    uint8_t emf = hal_read(PARAM_LEVEL_EMF) != 0;

    if (app.level_emf == emf)
        return;
    app.level_emf = emf;
    if (level_is_voltage()) {
        app.rf_level = (int16_t)tenths_from_volts(app.level_volts, app.level_offset);
        shift_rf_level(EMF_LEVEL_SHIFT);
    }
}

void app_level_type_changed(void)
{
    if (app.transmit || app.audio || app_menu_open())
        return;
    convert_level();
    if (level_is_voltage())
        output_rf_level();
    app_redraw();
}

/* A stepping increment belongs to one target: setting a new one replaces the old. */
static void clear_freq_incs(void)
{
    app.rf_freq_inc = 0;
    app.rf_freq_inc_text[0] = 0;
    app.mod_freq_inc = 0;
    app.mod_freq_inc_text[0] = 0;
}

static void clear_level_incs(void)
{
    app.rf_level_inc = 0;
    app.mod_level_inc = 0;
}

static void finish_mod_freq(int32_t scale, const char *unit)
{
    int32_t value;

    if (app.entering_inc) {
        if (!entry_value(scale, &value))
            return;
        if (value > MOD_FREQ_MAX) {
            gpib_report_entry_error(ENTRY_ERROR_MOD_FREQ_HIGH);
        } else if (value > 0) {
            clear_freq_incs();
            put_text(put_text(app.mod_freq_inc_text, app.entry), unit);
            app.mod_freq_inc = value;
            app.entering_inc = 0;
            entry_clear();
        }
        return;
    }
    if (!entry_value(scale, &value))
        return;
    if (value < MOD_FREQ_MIN || value > MOD_FREQ_MAX) {
        gpib_report_entry_error(value > MOD_FREQ_MAX ? ENTRY_ERROR_MOD_FREQ_HIGH : ENTRY_ERROR_MOD_FREQ_LOW);
        return;
    }
    put_text(put_text(app.mod_freq_text, app.entry), unit);
    app.mod.freq = (uint32_t)value;
    app.mod.sat_on = 0;
    entry_clear();
    apply_modulation();
    draw_mod_mark();
}

/* A new modulation kind switches the sub-audible tone off, as in the original, and sets a tone
 * level that the new kind does not take to 0: the tone shares the generator's modulation kind. */
static void set_mod_kind(uint8_t am, uint8_t pm)
{
    if (am != app.mod.am || pm != app.mod.pm) {
        app.mod.sat_on = 0;
        if (app.mod.sat_level > (am ? AM_MAX_PERCENT : SAT_LEVEL_MAX))
            app.mod.sat_level = 0;
    }
    app.mod.am = am;
    app.mod.pm = pm;
}

static uint32_t round_deviation(int32_t raw)
{
    if (raw > DEV_COARSE_ABOVE)
        return (uint32_t)((raw + DEV_STEP_COARSE / 2) / DEV_STEP_COARSE * DEV_STEP_COARSE);
    return (uint32_t)((raw + DEV_STEP_FINE / 2) / DEV_STEP_FINE * DEV_STEP_FINE);
}

/* An FM deviation, or with pm a PM depth (scale 1 rad = 10000). */
static void finish_mod_deviation(int32_t scale, uint8_t pm)
{
    int32_t value;

    if (!entry_value(scale, &value) || value < 0)
        return;
    if (value >= DEV_MAX_EXCLUSIVE) {
        gpib_report_entry_error(ENTRY_ERROR_MOD_LEVEL_HIGH);
        return;
    }
    if (app.entering_inc) {
        clear_level_incs();
        app.mod_level_inc = value;
        app.mod_level_inc_am = 0;
        app.mod_level_inc_pm = pm;
        app.entering_inc = 0;
        entry_clear();
        return;
    }
    app.mod.deviation = round_deviation(value);
    set_mod_kind(0, pm);
    entry_clear();
    apply_modulation();
}

static void finish_mod_am(void)
{
    int32_t value;

    if (!entry_value(10, &value) || value < 0)
        return;
    if (value >= AM_MAX_EXCLUSIVE) {
        gpib_report_entry_error(ENTRY_ERROR_MOD_LEVEL_HIGH);
        return;
    }
    if (app.entering_inc) {
        clear_level_incs();
        app.mod_level_inc = (value + 5) / 10;
        app.mod_level_inc_am = 1;
        app.mod_level_inc_pm = 0;
        app.entering_inc = 0;
        entry_clear();
        return;
    }
    app.mod.am_percent = (uint8_t)((value + 5) / 10);
    set_mod_kind(1, 0);
    entry_clear();
    apply_modulation();
}

/* SET MOD, LEVEL: the FM, AM and PM keys end a typed modulation level there. */
static uint8_t mod_level_field_selected(void)
{
    return app.group == GROUP_MOD && app.field == FIELD_LEVEL;
}

/*
 * Not in the original: elsewhere in the receiver test and in DUPLEX the FM, AM and PM keys set a
 * standard test modulation, as if the modulation frequency and level had been typed. In DUPLEX
 * the transmitter measurement follows the new kind. A sub-audible
 * tone stops, as it does after a typed modulation frequency, and the modulation is switched on.
 * With a sideband it is the SSB test: AM at 0 %, the generator 1 kHz off the frequency shown.
 */
static void preset_modulation(uint8_t am, uint8_t pm, uint8_t sideband)
{
    uint8_t old_sideband = app.sideband;

    app.sideband = am ? sideband : SIDEBAND_NONE;
    app.mod.freq = PRESET_MOD_FREQ;
    app.mod_freq_text[0] = 0;
    app.mod.sat_on = 0;
    set_mod_kind(am, pm);
    if (am)
        app.mod.am_percent = app.sideband != SIDEBAND_NONE ? 0u : PRESET_AM_PERCENT;
    else
        app.mod.deviation = pm ? PRESET_PM_DEPTH : PRESET_FM_DEVIATION;
    if (app.mod.off) {
        app.mod.off = 0;
        meter_set_mod_off(0);
    }
    apply_modulation();
    if (app.sideband != old_sideband)
        output_rf_freq();
    draw_mod_mark();
}

static uint8_t am_preset_on(void)
{
    return app.mod.am && app.mod.am_percent == PRESET_AM_PERCENT && app.mod.freq == PRESET_MOD_FREQ
           && !app.mod.sat_on && !app.mod.off;
}

/* Not in the original: from the front panel, AM pressed again in the receiver test goes on to
 * USB, then LSB, then back to AM. With any other modulation, or with it switched off, the key
 * first sets AM. Over GPIB it always does, so that a program that sends it twice gets what it
 * asked for. A sideband that would put the generator out of its range is left out. */
static uint8_t next_am_sideband(void)
{
    uint8_t next = SIDEBAND_NONE;

    if (!front_panel_key || app.duplex || app.audio)
        return SIDEBAND_NONE;
    if (app.sideband == SIDEBAND_USB)
        next = SIDEBAND_LSB;
    else if (app.sideband == SIDEBAND_NONE && am_preset_on())
        next = rf_freq_fits(app.rf_freq, SIDEBAND_USB) ? SIDEBAND_USB : SIDEBAND_LSB;
    return rf_freq_fits(app.rf_freq, next) ? next : SIDEBAND_NONE;
}

/* Selects the RF socket; a level outside its range moves by the attenuator value. The caller sets
 * the level and the switch, with output_rf_level. */
static void select_socket(uint8_t bnc)
{
    if (bnc == app.bnc_selected)
        return;
    app.bnc_selected = bnc;
    int16_t loss_difference = (int16_t)(level_socket_loss(0) - level_socket_loss(1));

    shift_rf_level(loss_difference < 0 ? (int16_t)-loss_difference : loss_difference);
}

static void toggle_socket(void)
{
    select_socket(!app.bnc_selected);
    output_rf_level();
    if (!app.duplex)
        app_draw_external_attenuator(EXT_MARK_COL, EXT_MARK_ROW, app.bnc_selected);
}

static void select_group(group_t group)
{
    app.group = group;
    app.field = FIELD_NONE;
    app.entering_inc = 0;
    app.mod_freq_text[0] = 0;
    entry_clear();
}

static void select_field(field_t field)
{
    if (app.group == GROUP_NONE || app.group == GROUP_SINAD)
        return;
    app.field = field;
    app.entering_inc = 0;
    app.mod_freq_text[0] = 0;
    entry_clear();
}

static void move_rf_freq(int32_t delta)
{
    int32_t lowest = RF_FREQ_MIN + (app.sideband == SIDEBAND_LSB ? SIDEBAND_OFFSET : 0);
    int32_t highest = RF_FREQ_MAX - (app.sideband == SIDEBAND_USB ? SIDEBAND_OFFSET : 0);
    int32_t value = app.rf_freq + app.rf_freq_rest + delta;

    if (value < lowest)
        value = lowest;
    if (value > highest)
        value = highest;
    set_rf_freq(value);
}

static void step_rf_freq(int32_t delta)
{
    move_rf_freq(delta);
    output_rf_freq();
}

/* Handles a frequency unit key; scale is for RF frequency in 10 Hz and modulation in 0.1 Hz. */
static void freq_unit_key(int32_t rf_scale, int32_t mod_scale, const char *unit)
{
    if (app.field != FIELD_FREQ || !app.entry_len)
        return;
    if (app.group == GROUP_RF && rf_scale)
        finish_rf_freq(rf_scale, unit);
    else if (app.group == GROUP_MOD && mod_scale)
        finish_mod_freq(mod_scale, unit);
}

uint8_t app_is_transmit(void) { return app.transmit; }
uint8_t app_tx_manual(void) { return tx_manual(); }
uint8_t app_ac_coupled(void) { return app.ac_coupled; }
uint8_t app_filter(void) { return app.transmit ? tx_filter() : app.filter; }
uint8_t app_held(void) { return app.held; }
uint8_t app_mod_off(void) { return app.mod.off; }
uint8_t app_input_select(void) { return app.transmit ? tx_input_select() : !app.bnc_selected; }
uint8_t app_is_duplex(void) { return app.duplex; }

uint8_t app_sinad_mode(void)
{
    if (app.transmit)
        return 0;
    return meter_mode() == MEASURE_SINAD ? 1u : (meter_mode() == MEASURE_SN ? 2u : 0u);
}

uint8_t app_distortion_on(void)
{
    return app.transmit ? tx_distortion_on() : meter_mode() == MEASURE_DISTORTION;
}

static void key_action(uint8_t code);

/* A recalled increment has no typed text: whole hertz, or kilohertz without trailing zeros. */
static void format_inc_freq(char *out, int32_t tenths_hz)
{
    uint32_t hz = (uint32_t)(tenths_hz + 5) / 10u;

    if (hz < 1000u) {
        put_text(put_fixed(out, hz, 0), "Hz");
    } else {
        uint8_t decimals = 3;

        while (decimals && hz % 10u == 0u) {
            hz /= 10u;
            decimals--;
        }
        put_text(put_fixed(out, hz, decimals), "kHz");
    }
}

static void capture_settings(instrument_settings *s)
{
    uint8_t vertical[SCOPE_PM + 1], single;

    *s = (instrument_settings){0};
    s->transmit = app.transmit;
    s->duplex = app.duplex;
    s->level_tenths = app.rf_level;
    s->level_unit = app.level_unit;
    s->level_volts = app.level_volts;
    s->level_offset = app.level_offset;
    s->mod_freq_inc = app.mod_freq_inc;
    s->mod_level_inc = app.mod_level_inc;
    s->mod_level_inc_am = app.mod_level_inc_am;
    s->deviation = app.mod.deviation;
    s->am_percent = app.mod.am_percent;
    s->sat_level = (int32_t)app.mod.sat_level;
    s->mod_off = app.mod.off;
    s->ac_coupled = app.ac_coupled;
    s->sinad = app_sinad_mode();
    s->distortion = app_distortion_on();
    s->scope_shown = app.scope_shown;
    scope_get_settings(&s->scope_timebase, vertical, &single);
    s->scope_single = single;
    s->scope_rx_am = app.transmit ? vertical[SCOPE_AM] : vertical[SCOPE_RX];
    s->scope_fm = app.transmit ? vertical[SCOPE_FM] : 0u;
    s->scope_pm = app.transmit ? vertical[SCOPE_PM] : 0u;

    s->audio = app.audio;
    if (app.transmit || app.audio) {
        tx_get_settings(s);
        if (app.audio) {
            s->input_select = !app.bnc_selected;
            s->mod_kind = 0; /* this mode has no modulation */
            s->sideband = SIDEBAND_NONE;
            s->filter = app.filter;
            s->distortion = app_distortion_on();
        }
    } else {
        s->rf_hz = (uint32_t)app.rf_freq * 10u;
        s->rf_inc_10hz = app.rf_freq_inc;
        s->rf_level_inc = app.rf_level_inc;
        s->af_freq = app.mod.sat_on ? (int32_t)app.mod.sat_freq : (int32_t)app.mod.freq;
        s->sat_on = app.mod.sat_on;
        s->af_level = app.duplex ? tx_duplex_af_level() : 1000;
        s->mod_kind = generator_mod_kind();
        s->level_is_am = app.mod.am;
        s->sideband = app.sideband;
        s->input_select = app.duplex ? (app.one_port ? DUPLEX_INPUT_ONE_PORT : DUPLEX_INPUT_TWO_PORT) : !app.bnc_selected;
        s->filter = app.filter;
        s->group = app.group == GROUP_RF ? 2u : (app.group == GROUP_MOD ? 1u : (app.group == GROUP_AF ? 3u : 0u));
        if (app.duplex)
            s->scope_rx_am = 0;
        s->field = app.field == FIELD_FREQ ? 4u : (app.field == FIELD_LEVEL ? 2u : 0u);
    }
}

static void show_audio_screen(void)
{
    clear_screen();
    readings_clear();
    app.scope_shown = 0;
    draw_bar_charts();
    app_redraw();
    draw_af_frequency();
    tx_publish_settings();
}

static void swap_audio_input(void)
{
    af_filter filter = app.filter;
    uint8_t ac_coupled = app.ac_coupled;

    app.filter = app.audio_filter;
    app.ac_coupled = app.audio_ac_coupled;
    app.audio_filter = filter;
    app.audio_ac_coupled = ac_coupled;
}

static void enter_audio(uint8_t distortion)
{
    entry_clear();
    draw_cursor();
    app.audio = 1;
    app.group = GROUP_NONE;
    app.field = FIELD_NONE;
    app.entering_inc = 0;
    layout = &audio_layout;
    app.mode_before_audio = meter_mode();
    meter_set_mode(distortion ? MEASURE_DISTORTION : MEASURE_DBV);
    swap_audio_input();
    start_measuring();
    meter_clear_scope_limits();
    tx_audio_begin();
    show_audio_screen();
}

static void leave_audio_if_active(void)
{
    if (!app.audio)
        return;
    app.audio = 0;
    layout = &receiver_layout;
    meter_set_mode(app.mode_before_audio);
    swap_audio_input();
    tx_audio_end();
}

static void show_receiver_screen(void)
{
    clear_screen();
    readings_clear();
    convert_level();
    output_rf_level();
    output_rf_freq();
    apply_modulation();
    app.scope_shown = 0;
    draw_bar_charts();
    app_redraw();
    draw_af_frequency();
    tx_publish_settings();
}

/* From another test. */
static void enter_receiver(void)
{
    start_measuring();
    show_receiver_screen();
}

/* A level can fall outside the range when the external attenuator changes. */
static void limit_rf_level(void)
{
    int16_t limited = app.rf_level;

    if (limited > level_max())
        limited = level_max();
    else if (limited < level_min())
        limited = level_min();
    if (limited == app.rf_level)
        return;
    if (level_is_voltage())
        app.level_offset = (int16_t)(app.level_offset + limited - app.rf_level);
    app.rf_level = limited;
}

static void output_rf_level(void)
{
    limit_rf_level();
    if (app.duplex && app.one_port)
        level_set_one_port(app.rf_level);
    else
        level_set(app.rf_level, app.bnc_selected);
}

static void show_duplex_screen(void)
{
    clear_screen();
    readings_clear();
    convert_level();
    output_rf_level();
    output_rf_freq();
    apply_modulation();
    tx_duplex_begin(generator_mod_kind());
    tx_duplex_set_one_port(app.one_port);
    draw_bar_charts();
    app_redraw();
    tx_publish_settings();
}

static void set_one_port(uint8_t one_port)
{
    app.one_port = one_port;
    app.bnc_selected = !one_port;
    if (app.rf_level > level_max())
        app.rf_level = level_max();
    tx_duplex_set_one_port(one_port);
    output_rf_level();
}

/* The receiver test goes on with the socket that SELECT chose in the transmitter test. */
static void leave_transmit_if_active(void)
{
    if (app.transmit) {
        app.transmit = 0;
        select_socket(!tx_input_select());
        tx_leave();
    }
}

static void enter_duplex(void)
{
    leave_transmit_if_active();
    if (app.duplex)
        return;
    receiver_state = app;
    app = duplex_state;
    /* The increments are those of the receiver test. */
    app.rf_freq_inc = receiver_state.rf_freq_inc;
    memcpy(app.rf_freq_inc_text, receiver_state.rf_freq_inc_text, sizeof app.rf_freq_inc_text);
    app.rf_level_inc = receiver_state.rf_level_inc;
    app.duplex = 1;
    app.sideband = SIDEBAND_NONE;
    app.held = 0;
    app.prompt = 0;
    app.scope_shown = 0;
    app.mod.freq = DUPLEX_FIXED_MOD_FREQ;
    entry_clear();
    layout = &duplex_layout;
    start_measuring();
    meter_clear_scope_limits();
}

/* Back to the receiver settings; the caller shows the next screen. */
static void leave_duplex(void)
{
    if (!app.duplex)
        return;
    duplex_state = app;
    duplex_state.duplex = 0;
    if (duplex_state.group == GROUP_TX) {
        duplex_state.group = GROUP_NONE;
        duplex_state.field = FIELD_NONE;
    }
    app = receiver_state;
    app.duplex = 0;
    app.held = 0;
    layout = &receiver_layout;
    meter_prepare_transmit(0);
    meter_set_filter(app.filter);
    tx_duplex_end();
}

static void apply_settings(const instrument_settings *s);

/* RECALL 00: the settings at the last power-off. */
static void recall_last_session(void)
{
    instrument_settings settings = {0};

    if (!settings_image_plausible(last_session))
        return; /* damaged or never stored: the settings stay as they are */
    settings_from_image(last_session, &settings);
    apply_settings(&settings);
}

static void apply_settings(const instrument_settings *s)
{
    end_sensitivity();
    /* An out-of-range value leaves that setting as it was. */
    uint8_t vertical[SCOPE_PM + 1] = {s->transmit ? 0xFFu : s->scope_rx_am, s->transmit ? s->scope_rx_am : 0xFFu,
                                      s->scope_fm, s->scope_pm};

    scope_set_settings(s->scope_timebase, vertical, s->scope_single);
    leave_audio_if_active();
    if (app.duplex && !s->duplex)
        leave_duplex();
    if (s->transmit) {
        leave_transmit_if_active();
        tx_set_settings(s);
        entry_clear();
        app.transmit = 1;
        app.scope_shown = 0;
        meter_clear_scope_limits();
        readings_clear();
        tx_enter();
        return;
    }

    leave_transmit_if_active();
    if (s->audio) {
        tx_set_settings(s);
        app.audio_filter = s->filter <= AF_FILTER_LOW_PASS_300 ? (af_filter)s->filter : AF_FILTER_BAND_PASS;
        app.audio_ac_coupled = s->ac_coupled;
        enter_audio(s->distortion);
        return;
    }
    if (s->duplex) {
        enter_duplex();
        app.one_port = s->input_select == DUPLEX_INPUT_ONE_PORT;
        app.bnc_selected = !app.one_port;
    }
    if (s->rf_hz >= RF_FREQ_MIN * 10L && s->rf_hz <= (uint32_t)RF_FREQ_MAX * 10u)
        set_rf_freq((int32_t)(s->rf_hz / 10u));
    if (!s->duplex)
        app.bnc_selected = s->input_select == 0;
    {
        int32_t tenths = s->level_unit == LEVEL_UNIT_DBM ? s->level_tenths
                                                         : tenths_from_volts(s->level_volts, s->level_offset);

        app.s_units_shown = 0;
        if (level_in_range(tenths)) {
            app.rf_level = (int16_t)tenths;
            app.level_unit = s->level_unit;
            app.level_volts = s->level_volts;
            app.level_offset = s->level_offset;
        }
    }
    app.rf_freq_inc = s->rf_inc_10hz >= 0 && s->rf_inc_10hz <= RF_FREQ_MAX ? s->rf_inc_10hz : 0;
    app.rf_freq_inc_text[0] = 0;
    if (app.rf_freq_inc >= RF_INC_MHZ_FROM)
        format_rf_value(app.rf_freq_inc_text, app.rf_freq_inc);
    else if (app.rf_freq_inc)
        put_text(put_fixed(app.rf_freq_inc_text, (uint32_t)app.rf_freq_inc, 2), "kHz");
    app.rf_level_inc = s->rf_level_inc >= 0 && s->rf_level_inc <= RF_LEVEL_INC_MAX ? s->rf_level_inc : 0;
    app.mod_freq_inc = s->mod_freq_inc >= 0 && s->mod_freq_inc <= MOD_FREQ_MAX ? s->mod_freq_inc : 0;
    app.mod_freq_inc_text[0] = 0;
    if (app.mod_freq_inc)
        format_inc_freq(app.mod_freq_inc_text, app.mod_freq_inc);
    app.mod_level_inc = s->mod_level_inc >= 0
                                && s->mod_level_inc <= (s->mod_level_inc_am ? AM_MAX_PERCENT : DEV_MAX_EXCLUSIVE - 1)
                            ? s->mod_level_inc
                            : 0;
    app.mod_level_inc_am = s->mod_level_inc_am;
    app.mod_level_inc_pm = !s->mod_level_inc_am && s->mod_kind == 3u; /* stored in the unit of the level */
    app.mod.freq = (uint32_t)(s->af_freq > 0 ? s->af_freq : 10000);
    if (s->deviation <= (uint32_t)DEV_MAX_VALUE)
        app.mod.deviation = s->deviation;
    if (s->am_percent <= AM_MAX_PERCENT)
        app.mod.am_percent = s->am_percent;
    /* A sub-audible tone with a damaged frequency or level is not sent. */
    app.mod.sat_on = s->sat_on && s->sat_freq >= (int32_t)SAT_FREQ_MIN && s->sat_freq <= (int32_t)SAT_FREQ_MAX
                     && s->sat_level >= 0
                     && s->sat_level <= (s->level_is_am ? AM_MAX_PERCENT : (int32_t)SAT_LEVEL_MAX);
    if (app.mod.sat_on) {
        app.mod.sat_freq = s->sat_freq;
        app.mod.sat_level = s->sat_level;
    }
    app.mod.am = s->mod_kind == 1u;
    app.mod.pm = s->mod_kind == 3u;
    app.mod.off = s->mod_off;
    /* A sideband that does not fit the recalled modulation ends with the next apply_modulation. */
    app.sideband = s->duplex || s->sideband > SIDEBAND_LSB || !rf_freq_fits(app.rf_freq, s->sideband)
                       ? SIDEBAND_NONE
                       : s->sideband;
    app.mod_freq_text[0] = 0;
    app.group = s->group == 2u ? GROUP_RF : (s->group == 1u ? GROUP_MOD : (s->group == 3u && s->duplex ? GROUP_AF : GROUP_NONE));
    app.field = s->field == 4u ? FIELD_FREQ : (s->field == 2u ? FIELD_LEVEL : FIELD_NONE);
    app.entering_inc = 0;
    entry_clear();

    meter_set_mod_off(app.mod.off);
    meter_set_mode(s->distortion ? MEASURE_DISTORTION
                                 : (s->sinad == 1u ? MEASURE_SINAD : (s->sinad == 2u ? MEASURE_SN : MEASURE_DBV)));
    app.ac_coupled = s->ac_coupled;
    meter_set_ac_coupled(app.ac_coupled);
    app.filter = s->filter <= AF_FILTER_LOW_PASS_300 ? (af_filter)s->filter : AF_FILTER_BAND_PASS;
    meter_set_filter(app.filter);

    if (s->duplex) {
        app.mod.freq = DUPLEX_FIXED_MOD_FREQ;
        tx_duplex_set_af_level_value(s->af_level);
        show_duplex_screen();
        return;
    }
    show_receiver_screen();
    if (s->scope_shown)
        show_scope();
}

static uint8_t rf_level_entry_active(void)
{
    return app.group == GROUP_RF && app.field == FIELD_LEVEL && app.entry_len && !app.entering_inc;
}

static uint8_t rf_level_inc_entry_active(void)
{
    return app.group == GROUP_RF && app.field == FIELD_LEVEL && app.entry_len && app.entering_inc;
}

/* Without any frequency increment, the receiver test goes to the middle of the next amateur band. */
static void step_band(int8_t direction)
{
    uint32_t middle = ham_band_step((uint32_t)app.rf_freq, direction, RF_FREQ_MIN, RF_FREQ_MAX);

    if (middle) {
        set_rf_freq((int32_t)middle);
        output_rf_freq();
    }
}

/* Without any level increment, the receiver test goes to the next S step, as far as the level
 * range allows, and shows the level in S units from then on. */
static void step_s_units(int8_t direction)
{
    int16_t step;

    if (!ham_s_step(app.rf_level, ham_s9((uint32_t)app.rf_freq), direction, &step) || !level_in_range(step))
        return;
    step_rf_level((int16_t)(step - app.rf_level));
    app.s_units_shown = 1;
}

/* The arrow keys act on whichever target the increment was set for. */
static void step_freq_key(int8_t direction)
{
    if (app.rf_freq_inc) {
        step_rf_freq(direction * app.rf_freq_inc);
    } else if (!app.mod_freq_inc) {
        if (!app.duplex)
            step_band(direction);
    } else {
        int32_t freq = (int32_t)app.mod.freq + direction * app.mod_freq_inc;

        if (freq >= MOD_FREQ_MIN && freq <= MOD_FREQ_MAX) {
            app.mod.freq = (uint32_t)freq;
            app.mod_freq_text[0] = 0;
            apply_modulation();
        }
    }
}

static void step_level_key(int8_t direction)
{
    if (app.rf_level_inc) {
        step_rf_level((int16_t)(direction * app.rf_level_inc));
    } else if (!app.mod_level_inc) {
        if (!app.duplex)
            step_s_units(direction);
    } else if (app.mod_level_inc && app.mod_level_inc_am == app.mod.am && app.mod_level_inc_pm == app.mod.pm) {
        int32_t step = direction * app.mod_level_inc;

        if (app.mod.am) {
            int32_t percent = (int32_t)app.mod.am_percent + step;

            if (percent < 0 || percent > AM_MAX_PERCENT)
                return;
            app.mod.am_percent = (uint8_t)percent;
        } else {
            int32_t deviation = (int32_t)app.mod.deviation + step;

            if (deviation < 0 || deviation > DEV_MAX_VALUE)
                return;
            app.mod.deviation = (uint32_t)deviation;
        }
        apply_modulation();
    }
}

/*
 * Sensitivity search (not in the original): with SINAD or S/N marked, a target typed and ended
 * with dB. The box between the bar charts says what the search is doing; any key or knob turn
 * ends it and closes the box.
 */
static char *put_level_dbm(char *out, int16_t level)
{
    if (level < 0)
        *out++ = '-';
    return put_text(put_fixed(out, (uint32_t)(level < 0 ? -level : level), 1), "dBm");
}

/* The level as a voltage, PD or EMF as the parameter says; as GEN LEVEL shows it if it was typed so. */
static void put_level_volts(char *out)
{
    uint8_t emf = hal_read(PARAM_LEVEL_EMF) != 0;
    double volts = level_is_voltage() ? app.level_volts * pow(10.0, app.level_offset / 200.0)
                                      : VOLTS_AT_0DBM * pow(10.0, app.rf_level / 200.0) * (emf ? 2.0 : 1.0);

    format_voltage(out, volts);
    put_text(out + strlen(out), emf ? " EMF" : " PD");
}

static void draw_sens_box(void)
{
    char title[SENS_TEXT_WIDTH + 1];
    char lines[SENS_LINES][SENS_TEXT_WIDTH + 1];
    char dbm[SENS_TEXT_WIDTH + 1], volts[SENS_TEXT_WIDTH + 1];
    uint8_t count = 0, problems = sens_problems();
    uint8_t sn = meter_mode() == MEASURE_SN;

    memset(lines, 0, sizeof lines);
#define LINE(text) put_text(lines[count++], text)
    put_text(put_text(put_fixed(title, (uint32_t)sens_target(), 1), "dB "), sn ? "S/N" : "SINAD");
    switch (sens_phase_now()) {
    case SENS_CHECKING:
        if (!sens_checked()) {
            LINE("CHECKING S9");
            break;
        }
        /* What the user has to put right; INCR as on the increment key. */
        if (problems & SENS_AF_LOW)
            LINE("INCR AF LEVEL");
        if (problems & SENS_AF_HIGH)
            LINE("DECR AF LEVEL");
        if (problems & SENS_AF_FREQ)
            LINE("FREQ NOT 1kHz");
        if (problems & SENS_NO_READING)
            LINE("MOD IS OFF");
        else if (problems & SENS_RATIO_LOW)
            LINE(sn ? "S9 S/N LOW" : "S9 SINAD LOW");
        break;
    case SENS_SEARCHING:
        LINE("SEARCHING");
        break;
    case SENS_FOUND:
        /* First in the unit GEN LEVEL was typed in: makers quote sensitivity either way. */
        put_level_dbm(dbm, app.rf_level);
        put_level_volts(volts);
        LINE("FOUND AT");
        LINE(level_is_voltage() ? volts : dbm);
        LINE(level_is_voltage() ? dbm : volts);
        break;
    case SENS_LIMIT:
        LINE("NOT FOUND:");
        LINE("LEVEL LIMIT");
        break;
    case SENS_UNSTEADY:
        LINE("NOT FOUND:");
        LINE("UNSTEADY");
        break;
    case SENS_NO_S9:
        LINE("S9 OUTSIDE");
        LINE("LEVEL RANGE");
        break;
    case SENS_OFF:
        return;
    }
#undef LINE
    if (app.scope_shown)
        return;
    clear_area(SENS_BOX_LEFT, SENS_BOX_RIGHT, SENS_BOX_TOP, SENS_BOX_BOTTOM);
    screen_frame(SENS_BOX_LEFT, SENS_BOX_TOP, SENS_BOX_RIGHT, SENS_BOX_BOTTOM);
    screen_print(SENS_TEXT_COL, SENS_TITLE_ROW, title);
    for (uint8_t i = 0; i < SENS_LINES; i++)
        screen_print(SENS_TEXT_COL, (uint8_t)(SENS_FIRST_LINE_ROW + 2u * i), lines[i]);
    sens_box_shown = 1;
}

static void start_sensitivity(int32_t target)
{
    int16_t level;

    if (target < SENS_TARGET_MIN || target > SENS_TARGET_MAX) {
        /* The entry stays, as an out-of-range level does. */
        gpib_report_entry_error(target > SENS_TARGET_MAX ? ENTRY_ERROR_LEVEL_HIGH : ENTRY_ERROR_LEVEL_LOW);
        return;
    }
    entry_clear();
    if (app.scope_shown)
        show_bar_charts();
    level = sens_start((int16_t)target, meter_mode() == MEASURE_SN, app.rf_level, ham_s9((uint32_t)app.rf_freq),
                       level_min(), level_max(), hal_millis());
    if (level != app.rf_level)
        step_rf_level((int16_t)(level - app.rf_level));
    draw_sens_box();
}

uint8_t app_search_sensitivity(int32_t target)
{
    if (help_active() || tones_active() || overload_active() || app.held || app.prompt || app.transmit || app.duplex
        || app.audio)
        return 0;
    end_sensitivity();
    if (app_sinad_mode() == 0)
        select_measure(MEASURE_SINAD);
    app.settings_changed = 1;
    start_sensitivity(target);
    app_redraw();
    return 1;
}

static void poll_sensitivity(void)
{
    int16_t level;

    if (!sens_reading(meter_volts(), afcounter_hz(), meter_second_raw(), meter_second_valid(), hal_millis(), &level))
        return;
    if (level != app.rf_level) {
        step_rf_level((int16_t)(level - app.rf_level));
        app.settings_changed = 1;
        app_redraw();
    }
    draw_sens_box();
}

/* Ends a search, or closes the box with its result. */
static void end_sensitivity(void)
{
    if (sens_phase_now() == SENS_OFF)
        return;
    sens_stop();
    if (sens_box_shown && !app.scope_shown)
        clear_area(SENS_BOX_LEFT, SENS_BOX_RIGHT, SENS_BOX_TOP, SENS_BOX_BOTTOM);
    sens_box_shown = 0;
}

static uint8_t prompt_col(void)
{
    return app.prompt == KEY_STORE ? PROMPT_DIGITS_COL_STORE : PROMPT_DIGITS_COL_RECALL;
}

static void prompt_erase_cursor(void)
{
    if (app.prompt_cursor)
        screen_put((uint8_t)(prompt_col() + app.prompt_cursor_col), PROMPT_ROW + 1, ' ');
    app.prompt_cursor = 0;
}

/* The field stays selected but is not highlighted while a slot number is entered. */
static void redraw_after_prompt_change(void)
{
    if (app.transmit)
        tx_refresh();
    else
        app_redraw();
}

static void prompt_clear(void)
{
    prompt_erase_cursor();
    app.prompt = 0;
    print_field(PROMPT_COL, PROMPT_ROW, "", PROMPT_CLEAR_WIDTH);
    redraw_after_prompt_change();
}

static void prompt_start(uint8_t key)
{
    app.prompt = key;
    app.prompt_digits = 0;
    app.prompt_value = 0;
    app.prompt_cursor = 0;
    redraw_after_prompt_change();
    print_field(PROMPT_COL, PROMPT_ROW, key == KEY_STORE ? "STORE " : "RECALL", PROMPT_CLEAR_WIDTH);
}

static void prompt_show_cursor(void)
{
    app.prompt_cursor = 1;
    app.prompt_cursor_col = app.prompt_digits;
    screen_put((uint8_t)(prompt_col() + app.prompt_digits), PROMPT_ROW + 1, SCREEN_CURSOR);
}

/* Collects the two digits of a slot number; returns 1 if the key was used up. */
static uint8_t prompt_key(uint8_t code)
{
    int8_t digit = keys_digit(code);

    if (code == KEY_DELETE) {
        prompt_erase_cursor();
        if (app.prompt_digits) {
            app.prompt_digits--;
            app.prompt_value /= 10u;
            screen_put((uint8_t)(prompt_col() + app.prompt_digits), PROMPT_ROW, ' ');
        }
        prompt_show_cursor();
        return 1;
    }
    if (code == KEY_TX || code == KEY_RX) {
        prompt_clear();
        return 0;
    }
    if (digit < 0)
        return 0; /* other keys keep working and the prompt stays */

    prompt_erase_cursor();
    screen_put((uint8_t)(prompt_col() + app.prompt_digits), PROMPT_ROW, (uint8_t)('0' + digit));
    app.prompt_value = (uint8_t)(app.prompt_value * 10u + (uint8_t)digit);
    if (++app.prompt_digits == 1u) {
        prompt_show_cursor();
        return 1;
    }

    if (app.prompt_value > SETTINGS_SLOT_LAST) {
        /* Not a valid slot: the digits go away and the prompt stays. */
        prompt_erase_cursor();
        for (uint8_t i = 0; i < 2u; i++)
            screen_put((uint8_t)(prompt_col() + i), PROMPT_ROW, ' ');
        app.prompt_digits = 0;
        app.prompt_value = 0;
        return 1;
    }

    uint8_t key = app.prompt, slot = app.prompt_value;
    prompt_clear();
    if (key == KEY_STORE) {
        instrument_settings settings;

        capture_settings(&settings);
        settings_store(slot, &settings);
    } else {
        instrument_settings settings = {0};

        if (slot == SLOT_LAST_SESSION) {
            recall_last_session();
        } else if (settings_recall(slot, &settings)) {
            apply_settings(&settings);
        }
    }
    return 1;
}

void app_power_on(void)
{
    leds_set(LEDS_ALL, LEDS_ALL); /* all on until the first mode is shown, as in the original */
    control_set(CONTROL_NOVRAM_RECALL, 0);
    control_set(CONTROL_NOVRAM_RECALL, CONTROL_NOVRAM_RECALL);
    for (uint8_t i = 0; i < SETTINGS_IMAGE_SIZE; i++)
        last_session[i] = hal_read((uint16_t)(NOVRAM_START + i));
    modulation_silence(); /* the DACs of the AF generator start with anything */
    level_init();
    response_load(); /* before the first level: the frequency response correction */
    /* HOLD DISPLAY held while switching on waits for new firmware: a way in when a firmware
     * does not answer over USB. Only after the recall, since the NOVRAM saves its RAM again
     * when the power fails, and before the generator is set up. */
    if (keys_read() == KEY_HOLD_DISPLAY) {
        app_firmware_update();
        hal_boot_loader();
    }
    app_init();
    if (hal_restarted_after_hang()) {
        /* Without RECALL 00: it would bring the RF level of the last session, or what the firmware hung on. */
        screen_print_reverse(2, HANG_ROW, "RESTARTED AFTER THE FIRMWARE HUNG");
        return;
    }
    /* HELP held while switching on skips RECALL 00: a way out of a stored state that does not
     * work. Scanning the held key sets the key latch, so it is cleared, and the key does nothing
     * else. */
    if (param_power_on_recall()) {
        if (keys_read() != KEY_HELP)
            recall_last_session();
        keys_rearm();
    }
}

void app_silence(void)
{
    shack_stop();
    level_set_lowest();
    modulation_silence();
    leds_set(LEDS_MODULATION, 0);
}

void app_firmware_update(void)
{
    /* Upper case and .:-/ only: the codes of ( ) ' " hold small unit letters. */
    static const char *const notice[] = {
        "THE PROCESSOR WAITS IN ITS USB BOOT",
        "LOADER FOR NEW FIRMWARE.",
        "",
        "RF GENERATOR AT ITS LOWEST LEVEL.",
        "MODULATION AND AF GENERATOR OFF.",
        "KEYS AND GPIB DO NOT WORK.",
        "",
        "TO CANCEL: PICOTOOL REBOOT",
        "OR UNPLUG USB AND SWITCH OFF AND ON.",
    };

    app_silence();

    /* Above row 15, where a scope trace could still be drawn. */
    screen_set_output(1);
    screen_clear();
    screen_print_reverse(12, 2, "FIRMWARE UPDATE");
    for (uint8_t i = 0; i < sizeof notice / sizeof notice[0]; i++)
        screen_print(2, (uint8_t)(5 + i), notice[i]);
    screen_flush_all(); /* nothing draws after this */
}

void app_restore_screen(void)
{
    uint8_t scope = app.scope_shown;

    if (settings_pending) {
        settings_pending = 0;
        apply_settings(&pending_settings); /* draws the whole screen of the new mode */
        gpib_redraw_indicators();
        return;
    }

    /* Every mode sets its RF level again here, as the register menu and the calibration data menu
     * may have changed it. */
    if (app.audio) {
        level_set_parked(0);
        show_audio_screen();
        if (scope)
            show_scope();
        if (app.held) {
            draw_readings();
            draw_af_frequency();
        }
    } else if (app.duplex) {
        show_duplex_screen();
        if (app.held) {
            tx_duplex_draw_held_readings();
            draw_readings();
        }
    } else if (app.transmit) {
        tx_resume();
        if (app.held)
            tx_draw_held_readings();
    } else {
        show_receiver_screen();
        if (scope)
            show_scope();
        if (app.held) {
            draw_readings();
            draw_af_frequency();
        }
    }
    gpib_redraw_indicators();
}

/* Draws an open HELP or TONES menu again; returns 0 if there is none. */
uint8_t app_menu_open(void)
{
    return help_active() || tones_active();
}

static uint8_t redraw_menu(void)
{
    if (help_active())
        help_redraw();
    else if (tones_active())
        tones_redraw();
    else
        return 0;
    return 1;
}

void app_return_to_measuring(const instrument_settings *settings)
{
    end_sensitivity();
    app.held = 0;
    app.prompt = 0;
    app.prompt_cursor = 0;
    entry_clear();
    if (redraw_menu()) {
        /* The menu and a running self test go on with the settings they have. */
        if (settings) {
            pending_settings = *settings;
            settings_pending = 1;
        }
        return;
    }
    if (settings) {
        apply_settings(settings); /* draws the whole screen of the new mode */
        gpib_redraw_indicators();
        return;
    }
    /* A controller may read right away, as from the original. The screen shows the readings again
     * with the next measurement. */
    readings_keep();
    app_restore_screen();
    readings_restore_cleared();
}

void app_draw_external_attenuator(uint8_t col, uint8_t row, uint8_t bnc)
{
    for (uint8_t i = 0; i < EXT_MARK_WIDTH; i++) {
        screen_put((uint8_t)(col + i), (uint8_t)(row - 1u), ' '); /* the top edge of the mark */
        screen_put((uint8_t)(col + i), row, ' ');
    }
    if (level_external_attenuator(bnc))
        screen_print_reverse(col, row, "EXT");
}

/* Marks a running sub-audible tone or repeating calling tones beside the modulation frequency. */
static void draw_mod_mark(void)
{
    uint8_t col = app.duplex ? DUPLEX_MOD_MARK_COL : MOD_MARK_COL;
    uint8_t row = app.duplex ? DUPLEX_MOD_MARK_ROW : MOD_MARK_ROW;

    for (uint8_t i = 0; i < MOD_MARK_WIDTH; i++) {
        screen_put((uint8_t)(col + i), (uint8_t)(row - 1u), ' ');
        screen_put((uint8_t)(col + i), row, ' ');
    }
    if (app.mod.sat_on)
        screen_print_reverse(col, row, "SAT");
    else if (tones_continuous())
        screen_print_reverse(col, row, "TS");
}

void app_tone_output(uint32_t tenths_hz)
{
    modulation_state state = app.mod;

    state.sat_on = 0;
    if (tenths_hz) {
        state.freq = tenths_hz;
    } else {
        state.deviation = 0;
        state.am_percent = 0;
    }
    modulation_apply(&state);
}

void app_tone_output_end(void)
{
    apply_modulation();
}

void app_format_tone_mod(char *out)
{
    if (app.transmit) {
        put_text(out, app.mod.am ? "MOD: AM" : "MOD: FM");
        return;
    }
    char *p = put_text(out, "MOD:");
    format_mod_level(p);
    while (*p)
        p++;
    put_text(p, app.mod.am ? " AM" : (app.mod.pm ? " PM" : " FM"));
}

uint8_t app_two_tone(void) { return tx_two_tone(); }

void app_two_tone_toggle(void)
{
    tx_set_two_tone(!tx_two_tone());
}

uint8_t app_sat_on(void) { return app.mod.sat_on; }
uint8_t app_sat_is_am(void) { return app.mod.am; }
uint8_t app_sat_is_pm(void) { return app.mod.pm; }
uint32_t app_sat_freq(void) { return app.mod.sat_freq; }
uint32_t app_sat_level(void) { return app.mod.sat_level; }

static void apply_sat(void)
{
    if (app.mod.sat_on) {
        app.mod.freq = DUPLEX_FIXED_MOD_FREQ;
        app.mod_freq_text[0] = 0;
    }
    apply_modulation();
}

uint8_t app_sat_set_freq(uint32_t tenths)
{
    if (tenths < SAT_FREQ_MIN || tenths > SAT_FREQ_MAX)
        return 0;
    app.mod.sat_freq = tenths;
    apply_sat();
    return 1;
}

/* The same limits as for a recalled tone. */
uint8_t app_sat_set_level(uint32_t value)
{
    if (value > (app.mod.am ? AM_MAX_PERCENT : SAT_LEVEL_MAX))
        return 0;
    app.mod.sat_level = value;
    apply_sat();
    return 1;
}

void app_sat_toggle(void)
{
    app.mod.sat_on = !app.mod.sat_on;
    app.settings_changed = 1;
    apply_sat();
}

void app_selftest_begin(void)
{
    if (app.transmit)
        tx_leave();
    else if (app.audio)
        tx_audio_end();
    else if (app.duplex)
        tx_duplex_end();
    tx_selftest_begin();
}

void app_selftest_end(void)
{
    tx_selftest_end();
    meter_prepare_transmit(0);
    meter_set_filter(app.filter);
    if (!app.transmit)
        meter_set_ac_coupled(app.ac_coupled);
    meter_set_filter_extra(0xC3u, 0u); /* the power range and demodulator switches of the loop */
    if (app.audio)
        tx_audio_begin();
    else {
        if (app.transmit)
            level_set_parked(tx_input_select()); /* at the other socket, as in the transmitter test, which comes back
                                                  * when HELP closes */
        else
            output_rf_level();
        output_rf_freq();
        apply_modulation();
    }
}

void app_format_increment(uint8_t reading, char *out)
{
    *out = 0;
    switch (reading) {
    case READING_RF_FREQ_INC:
        if (app.rf_freq_inc >= RF_INC_MHZ_FROM)
            put_text(put_fixed(out, (uint32_t)app.rf_freq_inc, 5), "MHz");
        else if (app.rf_freq_inc)
            put_text(put_fixed(out, (uint32_t)app.rf_freq_inc, 2), "kHz");
        break;
    case READING_RF_LEVEL_INC:
        if (app.rf_level_inc)
            put_text(put_fixed(out, (uint32_t)app.rf_level_inc, 1), "dB");
        break;
    case READING_AF_FREQ_INC:
        tx_format_af_freq_inc(out);
        break;
    case READING_AF_LEVEL_INC:
        tx_format_af_level_inc(out);
        break;
    case READING_MOD_FREQ_INC:
        put_text(out, app.mod_freq_inc_text);
        break;
    case READING_MOD_LEVEL_INC:
        if (app.mod_level_inc)
            format_mod_inc(out);
        break;
    default:
        break;
    }
}

overload_input app_overload_input(void)
{
    if (app.duplex)
        return app.one_port ? OVERLOAD_INPUT_N : OVERLOAD_INPUT_EITHER;
    return app_input_select() ? OVERLOAD_INPUT_N : OVERLOAD_INPUT_BNC;
}

void app_get_settings(instrument_settings *settings)
{
    capture_settings(settings);
}

void app_set_settings(const instrument_settings *settings)
{
    apply_settings(settings);
}

void app_key(uint8_t code)
{
    if (!overload_active() && gpib_front_panel_key(code)) {
        front_panel_key = 1;
        app_command_key(code);
        front_panel_key = 0;
    }
}

void app_command_key(uint8_t code)
{
    end_sensitivity(); /* any key ends a search, before it changes the screen */
    if (help_active()) {
        help_key(code);
        return;
    }
    if (tones_active()) {
        tones_key(code);
        return;
    }
    if (code == KEY_TONES && !app.held) {
        if (app.audio)
            tones_open_two_tone();
        else
            tones_open(app.transmit);
        return;
    }
    if (code == KEY_HELP) {
        if (app.held)
            gpib_print_page();
        else
            help_open();
        return;
    }
    app.settings_changed = 1;
    key_action(code);
    if (app.duplex)
        tx_duplex_set_modulation(generator_mod_kind());
    if (app.prompt && app.prompt_cursor)
        screen_put((uint8_t)(prompt_col() + app.prompt_cursor_col), PROMPT_ROW + 1, SCREEN_CURSOR);
    gpib_redraw_indicators();
}

/* What differs from the receiver test; returns 1 if the key has been dealt with. */
static uint8_t duplex_key(uint8_t code)
{
    switch (code) {
    case KEY_RX:
        leave_duplex();
        enter_receiver();
        return 1;
    case KEY_TX:
        leave_duplex();
        return 0;
    case KEY_DUPLEX:
    case KEY_SCOPE:
    case KEY_BAR_CHART:
    case KEY_DELTA_INCR:
        return 1;
    case KEY_SELECT:
        set_one_port(!app.one_port);
        break;
    case KEY_AF_GEN:
        app.group = GROUP_AF;
        app.field = FIELD_NONE;
        entry_clear();
        break;
    case KEY_FREQ:
        if (app.group == GROUP_RF)
            return 0;
        if (app.group == GROUP_NONE || app.group == GROUP_TX) {
            app.group = GROUP_TX;
            app.field = FIELD_FREQ;
            entry_clear();
        }
        break;
    case KEY_LEVEL:
        if (app.group == GROUP_RF || app.group == GROUP_MOD)
            return 0;
        if (app.group == GROUP_AF) {
            app.field = FIELD_LEVEL;
            entry_clear();
        }
        break;
    case KEY_RX_EQUALS_TX: {
        /* The transmitter's measured frequency; one that the generator cannot have leaves it as it is. */
        double steps = floor(tx_measured_hz() / 10.0 + 0.5);

        if (steps >= RF_FREQ_MIN && steps <= RF_FREQ_MAX && rf_freq_fits((int32_t)steps, app.sideband)) {
            set_rf_freq((int32_t)steps);
            output_rf_freq();
        }
        break;
    }
    case KEY_MHZ:
    case KEY_KHZ:
    case KEY_HZ:
    case KEY_DBM:
        if (app.group == GROUP_TX && app.entry_len) {
            if (code != KEY_DBM && tx_set_manual_frequency(app.entry, app.entry_len, code == KEY_MHZ ? 100000L
                                                           : (code == KEY_KHZ ? 100L : 0L),
                                                           code == KEY_MHZ ? "MHz" : (code == KEY_KHZ ? "kHz" : "")))
                entry_clear();
            break;
        }
        if (app.group == GROUP_AF && app.entry_len) {
            if (tx_duplex_set_af_level(app.entry, app.entry_len, code))
                entry_clear();
            break;
        }
        return 0;
    default:
        return 0;
    }
    app_redraw();
    return 1;
}

/* The receiver keys that also work in AUDIO TEST. */
static uint8_t audio_passes_key(uint8_t code)
{
    switch (code) {
    case KEY_SCOPE:
    case KEY_BAR_CHART:
    case KEY_SCOPE_VERT_EXPAND:
    case KEY_SCOPE_VERT_COMPRESS:
    case KEY_SCOPE_HORIZ_EXPAND:
    case KEY_SCOPE_HORIZ_COMPRESS:
    case KEY_SCOPE_REPEAT:
    case KEY_SCOPE_SINGLE:
    case KEY_DB:
    case KEY_AF_BAND_PASS:
    case KEY_AF_LOW_PASS:
    case KEY_AF_LOW_PASS_300:
    case KEY_AC_DC:
    case KEY_DISTORTION:
        return 1;
    default:
        return 0;
    }
}

static void key_action(uint8_t code)
{
    if (code == KEY_HOLD_DISPLAY) {
        toggle_hold();
        return;
    }
    if (app.held)
        return; /* every other key is inoperable while the display is held */

    if (app.prompt && prompt_key(code))
        return;
    if (code == KEY_STORE || code == KEY_RECALL) {
        if (code == KEY_RECALL || !hal_read(PARAM_STORE_DISABLE))
            prompt_start(code);
        return;
    }

    if (code == KEY_DUPLEX && !app.duplex) {
        leave_audio_if_active();
        enter_duplex();
        show_duplex_screen();
        return;
    }
    if (app.transmit) {
        if (code == KEY_RX) {
            leave_transmit_if_active();
            enter_receiver();
        } else if (code == KEY_AM_PERCENT && front_panel_key) {
            tx_am_key_again();
        } else if (code == KEY_RX_EQUALS_TX) {
            /* At the front panel the key fetches the other test's frequency. Over GPIB it works as in
             * the original: the generator gets the transmitter's, for the receiver test. */
            int32_t frequency = tx_frequency();

            if (front_panel_key)
                tx_set_frequency(app.rf_freq);
            else if (frequency && rf_freq_fits(frequency, app.sideband))
                set_rf_freq(frequency);
        } else {
            tx_key(code);
        }
        return;
    }
    if (app.duplex && duplex_key(code))
        return;
    if (app.audio) {
        if (code == KEY_RX) {
            leave_audio_if_active();
            enter_receiver();
            return;
        }
        if (code == KEY_TX) {
            leave_audio_if_active();
        } else if (tx_audio_key(code)) {
            return;
        } else if (!audio_passes_key(code)) {
            return;
        }
    } else if (code == KEY_AF_GEN && !app.duplex) {
        enter_audio(0);
        return;
    }

    switch (code) {
    case KEY_TX:
        entry_clear();
        draw_cursor();
        app.transmit = 1;
        app.scope_shown = 0;
        meter_clear_scope_limits();
        readings_clear();
        tx_set_input_select(!app.bnc_selected); /* one choice for both tests */
        tx_enter();
        return;
    case KEY_RX_EQUALS_TX: {
        int32_t frequency = tx_frequency();

        if (app.audio || !frequency || !rf_freq_fits(frequency, app.sideband))
            break;
        entry_clear();
        set_rf_freq(frequency);
        output_rf_freq();
        break;
    }
    case KEY_SCOPE:
        if (!app.scope_shown)
            show_scope();
        break;
    case KEY_BAR_CHART:
        if (app.scope_shown)
            show_bar_charts();
        break;
    case KEY_SCOPE_VERT_EXPAND:
    case KEY_SCOPE_VERT_COMPRESS:
        if (app.scope_shown)
            scope_step_vertical(code == KEY_SCOPE_VERT_COMPRESS ? 1 : -1);
        break;
    case KEY_SCOPE_HORIZ_EXPAND:
    case KEY_SCOPE_HORIZ_COMPRESS:
        if (app.scope_shown)
            scope_step_timebase(code == KEY_SCOPE_HORIZ_COMPRESS ? 1 : -1);
        break;
    case KEY_SCOPE_REPEAT:
    case KEY_SCOPE_SINGLE:
        if (app.scope_shown)
            scope_set_single_sweep(code == KEY_SCOPE_SINGLE);
        break;
    case KEY_DB:
        if (app.group == GROUP_SINAD) {
            int32_t target;

            if (app.entry_len && entry_value(10, &target))
                start_sensitivity(target);
        } else if (app.entering_inc && app.field == FIELD_LEVEL && app.entry_len) {
            int32_t value;

            if (!entry_value(10, &value))
                break;
            if (value > RF_LEVEL_INC_MAX) {
                gpib_report_entry_error(ENTRY_ERROR_LEVEL_HIGH);
            } else if (value > 0) {
                clear_level_incs();
                app.rf_level_inc = (int16_t)value;
                app.entering_inc = 0;
                entry_clear();
            }
        } else if (meter_mode() == MEASURE_DBV) {
            meter_toggle_db_relative();
        }
        break;
    case KEY_SELECT:
        toggle_socket();
        break;
    case KEY_RF_GEN:
        select_group(GROUP_RF);
        break;
    case KEY_SET_MOD:
        select_group(GROUP_MOD);
        break;
    case KEY_FREQ:
        if (!(app.duplex && app.group == GROUP_MOD))
            select_field(FIELD_FREQ);
        break;
    case KEY_LEVEL:
        select_field(FIELD_LEVEL);
        break;
    case KEY_DELTA_INCR:
        if (app.group != GROUP_NONE && app.group != GROUP_SINAD && app.field != FIELD_NONE) {
            app.entering_inc = 1;
            entry_clear();
        }
        break;
    case KEY_0: entry_add('0'); break;
    case KEY_1: entry_add('1'); break;
    case KEY_2: entry_add('2'); break;
    case KEY_3: entry_add('3'); break;
    case KEY_4: entry_add('4'); break;
    case KEY_5: entry_add('5'); break;
    case KEY_6: entry_add('6'); break;
    case KEY_7: entry_add('7'); break;
    case KEY_8: entry_add('8'); break;
    case KEY_9: entry_add('9'); break;
    case KEY_POINT: entry_add('.'); break;
    case KEY_MINUS: entry_add('-'); break;
    case KEY_DELETE:
        if (app.entry_len)
            app.entry[--app.entry_len] = 0;
        break;
    case KEY_MHZ:
        if (rf_level_inc_entry_active())
            gpib_report_entry_error(ENTRY_ERROR_LEVEL_INC_UNIT);
        else if (rf_level_entry_active())
            finish_rf_level_voltage(LEVEL_UNIT_V, 1.0);
        else
            freq_unit_key(100000L, 0, "MHz");
        break;
    case KEY_HZ:
        if (rf_level_inc_entry_active())
            gpib_report_entry_error(ENTRY_ERROR_LEVEL_INC_UNIT);
        else if (rf_level_entry_active())
            finish_rf_level_voltage(LEVEL_UNIT_UV, 0.000001);
        else if (app.group == GROUP_MOD && app.field == FIELD_LEVEL && app.entry_len)
            finish_mod_deviation(10, 0);
        else
            freq_unit_key(0, 10L, "Hz");
        break;
    case KEY_KHZ:
        if (rf_level_inc_entry_active())
            gpib_report_entry_error(ENTRY_ERROR_LEVEL_INC_UNIT);
        else if (rf_level_entry_active())
            finish_rf_level_voltage(LEVEL_UNIT_MV, 0.001);
        else if (app.group == GROUP_MOD && app.field == FIELD_LEVEL && app.entry_len)
            finish_mod_deviation(10000, 0);
        else
            freq_unit_key(100L, 10000L, "kHz");
        break;
    case KEY_AM_PERCENT:
        if (mod_level_field_selected()) {
            if (app.entry_len)
                finish_mod_am();
        } else {
            preset_modulation(1u, 0u, next_am_sideband());
        }
        break;
    case KEY_DBM:
        if (rf_level_inc_entry_active())
            gpib_report_entry_error(ENTRY_ERROR_LEVEL_INC_UNIT);
        else if (app.group == GROUP_RF && app.field == FIELD_LEVEL && app.entry_len)
            finish_rf_level();
        else if (app.field == FIELD_FREQ && app.entry_len)
            gpib_report_entry_error(app.group == GROUP_RF ? ENTRY_ERROR_RF_FREQ_UNIT : ENTRY_ERROR_MOD_FREQ_UNIT);
        break;
    case KEY_MOD_ON_OFF:
        app.mod.off = !app.mod.off;
        apply_modulation();
        meter_set_mod_off(app.mod.off);
        break;
    case KEY_SINAD_SN:
        if (front_panel_key && !app.duplex && app.group != GROUP_SINAD) {
            /* Not in the original: the first press only marks the reading, for a target to search
             * for. GPIB keeps the original's switching, which its SN command relies on. */
            if (meter_mode() != MEASURE_SINAD && meter_mode() != MEASURE_SN)
                select_measure((hal_read(PARAM_SN_DEFAULT) & 1u) ? MEASURE_SN : MEASURE_SINAD);
            select_group(GROUP_SINAD);
            app.field = FIELD_LEVEL;
        } else if (meter_mode() == MEASURE_SINAD) {
            select_measure(MEASURE_SN);
        } else if (meter_mode() == MEASURE_SN) {
            select_measure(MEASURE_SINAD);
        } else {
            select_measure((hal_read(PARAM_SN_DEFAULT) & 1u) ? MEASURE_SN : MEASURE_SINAD);
        }
        if (app.group == GROUP_SINAD)
            entry_clear(); /* a target typed for the other reading */
        break;
    case KEY_DISTORTION:
        if (app.group == GROUP_SINAD)
            select_group(GROUP_NONE);
        select_measure(meter_mode() == MEASURE_DISTORTION ? MEASURE_DBV : MEASURE_DISTORTION);
        break;
    case KEY_AC_DC:
        if (meter_mode() != MEASURE_DBV)
            break;
        app.ac_coupled = !app.ac_coupled;
        meter_set_ac_coupled(app.ac_coupled);
        if (!app.ac_coupled && app.filter == AF_FILTER_BAND_PASS)
            select_filter(AF_FILTER_LOW_PASS_50K); /* DC needs the wide filter */
        break;
    case KEY_AF_BAND_PASS:
        select_filter(AF_FILTER_BAND_PASS);
        break;
    case KEY_AF_LOW_PASS_300:
        select_filter(AF_FILTER_LOW_PASS_300);
        break;
    case KEY_FM:
        if (mod_level_field_selected()) {
            if (app.entry_len)
                finish_mod_deviation(10000, 0); /* an extension: the original needs kHz here */
        } else {
            preset_modulation(0u, 0u, SIDEBAND_NONE);
        }
        break;
    case KEY_PM:
        if (mod_level_field_selected()) {
            if (app.entry_len)
                finish_mod_deviation((int32_t)PM_UNITS_PER_RAD, 1u);
        } else {
            preset_modulation(0u, 1u, SIDEBAND_NONE);
        }
        break;
    case KEY_AF_LOW_PASS:
        select_filter(app.filter == AF_FILTER_LOW_PASS_50K ? AF_FILTER_LOW_PASS_300 : AF_FILTER_LOW_PASS_50K);
        break;
    case KEY_LEVEL_UP:
        step_level_key(1);
        break;
    case KEY_LEVEL_DOWN:
        step_level_key(-1);
        break;
    case KEY_FREQ_UP:
        step_freq_key(1);
        break;
    case KEY_FREQ_DOWN:
        step_freq_key(-1);
        break;
    default:
        return;
    }
    app_redraw();
}

/*
 * The steps of the VARIABLE control that came in since the last pass. The settings move one step
 * at a time, so the result is that of single steps (limits, step sizes), but the hardware is set
 * and the screen drawn once at the end, otherwise a fast turn would queue up behind the drawing.
 */
static void knob_rf(int8_t direction, uint32_t count)
{
    if (app.field == FIELD_FREQ) {
        for (uint32_t i = 0; i < count; i++)
            move_rf_freq(direction * rf_freq_resolution(app.rf_freq));
        output_rf_freq();
    } else if (app.field == FIELD_LEVEL) {
        uint8_t moved = 0;

        for (uint32_t i = 0; i < count; i++)
            moved |= move_rf_level(direction);
        if (moved)
            output_rf_level();
    }
}

/* One step of the modulation setting; returns whether it changed. */
static uint8_t move_mod(int8_t direction)
{
    if (app.field == FIELD_FREQ) {
        int32_t freq = (int32_t)app.mod.freq;
        int32_t step = freq < MOD_FREQ_FINE_LIMIT ? 1 : 10;
        freq += direction > 0 ? step : -step;
        if (freq < MOD_FREQ_MIN || freq > MOD_FREQ_MAX)
            return 0;
        app.mod.freq = (uint32_t)freq;
        app.mod_freq_text[0] = 0;
    } else if (app.field == FIELD_LEVEL && app.mod.am) {
        int16_t percent = (int16_t)(app.mod.am_percent + direction);
        if (percent < 0 || percent > AM_MAX_PERCENT)
            return 0;
        app.mod.am_percent = (uint8_t)percent;
    } else if (app.field == FIELD_LEVEL) {
        int32_t deviation = (int32_t)app.mod.deviation;
        int32_t step = deviation < DEV_COARSE_ABOVE ? DEV_STEP_FINE : DEV_STEP_COARSE;
        deviation += direction > 0 ? step : -step;
        if (deviation < 0 || deviation > DEV_MAX_VALUE)
            return 0;
        app.mod.deviation = (uint32_t)deviation;
    } else {
        return 0;
    }
    return 1;
}

static void knob_mod(int8_t direction, uint32_t count)
{
    uint8_t moved = 0;

    for (uint32_t i = 0; i < count; i++)
        moved |= move_mod(direction);
    if (moved)
        apply_modulation();
}

void app_knob(int8_t direction)
{
    app_knob_steps(direction);
}

void app_knob_steps(int32_t steps)
{
    int8_t direction = steps < 0 ? -1 : 1;
    uint32_t count = steps < 0 ? (uint32_t)-steps : (uint32_t)steps;

    if (!steps)
        return;
    gpib_note_knob(steps);
    if (regmenu_active()) {
        regmenu_knob(steps);
        return;
    }
    if (help_active()) {
        if (!overload_active() && gpib_variable_enabled())
            help_knob(steps);
        return;
    }
    if (app.held || overload_active() || tones_active() || !gpib_variable_enabled())
        return;
    end_sensitivity();
    app.settings_changed = 1;
    if (app.duplex && app.group == GROUP_AF) {
        if (app.field == FIELD_LEVEL && tx_duplex_knob_af_level(steps))
            app_redraw();
        return;
    }
    if (app.transmit || app.audio) {
        tx_knob(steps);
        return;
    }
    if (app.field == FIELD_NONE)
        return;
    if (app.group == GROUP_RF)
        knob_rf(direction, count);
    else if (app.group == GROUP_MOD)
        knob_mod(direction, count);
    app_redraw();
}
