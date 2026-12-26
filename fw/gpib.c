#include "gpib.h"

#include <stddef.h>

#include "ar488.h"
#include "app.h"
#include "bargraph.h"
#include "meter.h"
#include "hal.h"
#include "keys.h"
#include "params.h"
#include "level.h"
#include "readings.h"
#include "regs.h"
#include "response.h"
#include "tones.h"
#include "screen.h"
#include "selftest.h"
#include "sensitivity.h"
#include "settings.h"
#include "synth.h"
#include "tx.h"

#define REG_DATA 0xE048u
#define REG_ISR1 0xE049u
#define REG_ISR2 0xE04Au
#define REG_SERIAL_POLL 0xE04Bu
#define REG_ADDR_MODE 0xE04Cu
#define REG_AUX 0xE04Du
#define REG_ADDR 0xE04Eu
#define REG_EOS 0xE04Fu
#define REG_SWITCHES 0xE040u

#define ISR1_DATA_IN 0x01u
#define ISR1_DATA_OUT 0x02u
#define ISR1_DEVICE_CLEAR 0x08u
#define ISR1_END 0x10u
#define ISR1_ERROR 0x04u /* a byte was lost */
#define ISR2_ADDRESS_CHANGE 0x01u
#define ISR2_REMOTE_CHANGE 0x02u
#define ISR2_LOCKOUT_CHANGE 0x04u
#define ISR2_REMOTE 0x10u
#define ISR2_LOCKOUT 0x20u
#define ADDR_TALK_OR_LISTEN 0x06u
#define ADDR_TALKER 0x02u
#define ADDR_CONTROLLER 0x80u /* the chip is the controller in charge */

#define AUX_RESET 0x02u
#define AUX_CLEAR 0x00u
#define AUX_RETURN_TO_LOCAL 0x05u /* uPD7210: a pulse; 8291A: takes AUX_STAY_LOCAL back */
#define AUX_STAY_LOCAL 0x0Du
#define AUX_REGISTER_B_SETUP 0x23u
#define AUX_EOS_MODE 0x8Cu /* end a reception and send EOI on the EOS byte */
#define AUX_REGISTER_E_SETUP 0xA0u
#define ADDR_MODE_NORMAL 0x01u
#define ADDR_MODE_TALK_ONLY 0x80u
#define ADDR_DISABLE_SECOND 0xE0u
#define SWITCH_ADDRESS_MASK 0x1Fu
#define SWITCH_TALK_ONLY 0x20u
#define SWITCH_UPPER_CASE_FROM 0x30u
#define EOS_LF 0x0Au
#define EOS_ETX 0x03u
#define RELEASE_AFTER_MS 100u
#define BEEP_TOGGLES 255u
#define BEEP_HALF_PERIOD_US 185u
#define BEEP_ROUTE_BITS 0x30u
#define BEEP_FILTER_BASE 0x04u
#define BEEP_SWITCH_BIT 0x08u
#define BX_LENGTH_MASK 0x1Fu
#define BX_CONTINUE 0x20u
#define BX_CLEAR 0x40u
#define BX_RETURN 0x80u
#define BX_CONTINUE_POSITION 5u
#define BX_RETURN_POSITION 6u
#define BX_CONTINUE_MIN 8u
#define BX_RETURN_MIN 6u
#define BOX_POSITIONS 8u
#define ROW_PER_BOX 4u

#define INPUT_SIZE 128u
#define OUTPUT_SIZE 512u

#define TERM_ETX 0x03u
#define TERM_ETB 0x17u
#define TERM_LF 0x0Au

#define READING_ALL 39u
#define READING_SELF_TEST 40u /* not in the original */
#define READING_SEARCH 41u    /* not in the original */
#define READING_LAST_PLAIN 38u
#define MEMORY_READ_START 0xE000u
#define EEPROM_START 0xF000u
#define EEPROM_END 0xF800u
#define MAX_POKE_BYTES 64u
#define SETTINGS_RAM 0xEC00u
#define SETTINGS_RAM_END (SETTINGS_RAM + SETTINGS_IMAGE_SIZE)
#define SAVE_LINE_BYTES 16u
#define VERSION_TEXT "16"

/* The indicators in reverse field at the right of the screen. */
#define INDICATOR_COL 36u
#define INDICATOR_REM_ROW 16u
#define INDICATOR_ADR_ROW 18u
#define INDICATOR_SRQ_ROW 20u

/* The box beside the HELP key that offers a return to local. */
#define LOCAL_BOX_POSITION 7u
#define LOCAL_BOX_WIDTH 2u
#define LOCAL_BOX_COL 35u
#define LOCAL_BOX_TOP_ROW 28u
#define LOCAL_TEXT_COL 36u

/* The status byte sent in a serial poll. */
#define STATUS_DATA_READY 0x80u
#define STATUS_SERVICE_REQUEST 0x40u
#define STATUS_ERROR 0x20u
#define ERROR_NUMERIC_ENTRY 0x10u
#define ERROR_DATA 0x08u
#define ERROR_ABNORMAL 0x04u
#define ERROR_SYNTAX 0x02u
#define ERROR_OVERFLOW 0x01u

/* The levels of the SQ command. */
#define SRQ_ERRORS_ONLY 1u
#define SRQ_ALWAYS 2u

/*
 * Commands come in through two ports: the GPIB board and the serial port, which ar488.c
 * presents as a bus of its own. Each port has its own buffers, remote state and status byte;
 * the instrument and its settings are shared. Only one controller is in charge at a time:
 * while a program has the serial port open, the GPIB board is ignored, except that a printer
 * in talk-only mode still gets its page.
 */
#define PORT_BUS 0u    /* the GPIB board's uPD7210 */
#define PORT_SERIAL 1u /* the serial port */
#define PORT_COUNT 2u

typedef struct {
    uint8_t input[INPUT_SIZE];
    uint8_t input_len;
    uint8_t line_ready;
    uint8_t line_too_long; /* bytes were lost: the line is dropped at its end */
    uint8_t output[OUTPUT_SIZE];
    uint16_t output_head, output_tail;
    uint8_t output_added;
    uint8_t remote, lockout;
    uint8_t key_wanted; /* SK waits for a key */
} gpib_port;

static struct {
    uint8_t present;
    uint8_t intel; /* the chip is an Intel 8291A, not a uPD7210 */
    uint8_t upper_case;
    uint8_t data_out_ready;
    uint8_t last_sent; /* the byte the chip got last */
    uint8_t byte_lost; /* and nobody took it */
    uint8_t end_byte;  /* EOS_LF, or EOS_ETX after the EX command */
    int16_t knob_count;
    uint8_t address;   /* from the switches on the GPIB board */
    uint8_t addressed; /* by the controller on the bus */
    uint8_t controller; /* the chip took the bus over, at controller_since in ms */
    uint32_t controller_since;
    gpib_port ports[PORT_COUNT];
    uint8_t current;     /* the port of the line being run, and of its replies */
    uint8_t serial_open; /* a program has the serial port open, so the serial port is in charge */
    uint16_t serial_session; /* which opening of the port, 0 while it is closed */
    uint8_t serial_status; /* the status byte of the serial port; the bus's is in the chip */
    uint8_t talk_only;
    uint8_t indicators_shown;
    uint8_t request_shown;
    uint8_t request_level;
    uint8_t suppress_indicators;
    uint8_t variable_enabled;
    uint8_t last_error;
    uint8_t settings_image[SETTINGS_IMAGE_SIZE];
    uint8_t settings_received;
} gpib;

#define BUS (gpib.ports[PORT_BUS])
#define SERIAL (gpib.ports[PORT_SERIAL])

static gpib_port *port(void) { return &gpib.ports[gpib.current]; }

/* The port in charge, whose remote state, SK and service request count. */
static uint8_t active_port(void) { return gpib.serial_open ? PORT_SERIAL : PORT_BUS; }

static uint8_t in_remote(void) { return gpib.ports[active_port()].remote; }

/* HELP returns to local unless the controller has sent Local Lockout. */
static uint8_t local_possible(void)
{
    gpib_port *q = &gpib.ports[active_port()];

    return q->remote && !q->lockout;
}

typedef struct {
    char first, second;
    uint8_t key;
} key_command;

/* Commands that are simply the equivalent of a front panel key. */
static const key_command key_commands[] = {
    {'A', 'G', 2},  {'A', 'M', 62}, {'B', 'C', 33}, {'D', 'B', 46}, {'D', 'I', 59}, {'D', 'M', 22},
    {'D', 'X', 57}, {'F', 'D', 23}, {'F', 'M', 54}, {'F', 'R', 3},  {'F', 'U', 47}, {'H', 'P', 17},
    {'H', 'Z', 14}, {'K', 'Z', 30}, {'L', 'D', 24}, {'L', 'U', 48}, {'L', 'V', 51}, {'M', 'V', 30},
    {'M', 'Z', 6},  {'P', 'M', 38}, {'R', 'C', 35}, {'R', 'G', 58}, {'R', 'P', 63}, {'R', 'T', 50},
    {'R', 'X', 49}, {'S', 'C', 9},  {'S', 'M', 26}, {'S', 'T', 27}, {'S', 'W', 64}, {'T', 'D', 32},
    {'T', 'N', 25}, {'T', 'U', 40}, {'T', 'X', 1},  {'U', 'V', 14}, {'V', 'D', 31}, {'V', 'L', 6},
    {'V', 'U', 39},
};

/* Keys for the characters '-', '.', '/', '0' to '9'; the slash has none. */
static const uint8_t number_keys[13] = {45, 37, 0, 13, 4, 12, 20, 28, 36, 44, 52, 60, 5};

/* Soft keys XA to XG. */
static const uint8_t soft_keys[7] = {1, 49, 57, 25, 33, 9, 41};

static const char *line_pos;
static const char *line_end;

/* ---- status byte --------------------------------------------------------------------- */

static uint8_t read_status(uint8_t p)
{
    return p == PORT_BUS ? hal_read(REG_SERIAL_POLL) : gpib.serial_status;
}

static void write_status(uint8_t p, uint8_t status)
{
    if (p == PORT_BUS)
        hal_write(REG_SERIAL_POLL, status);
    else
        gpib.serial_status = status;
}

static void set_status(uint8_t bits, uint8_t request_service)
{
    uint8_t status = (uint8_t)(read_status(gpib.current) | bits);

    if (request_service) {
        status |= STATUS_SERVICE_REQUEST;
        if (!gpib.request_shown) {
            gpib.request_shown = 1;
            gpib_redraw_indicators();
        }
    }
    write_status(gpib.current, status);
}

static void report_error(uint8_t error_bits)
{
    set_status((uint8_t)(STATUS_ERROR | error_bits), gpib.request_level >= SRQ_ERRORS_ONLY);
}

static void report_data_ready(void)
{
    if (gpib.current != PORT_BUS || !gpib.talk_only)
        set_status(STATUS_DATA_READY, gpib.request_level == SRQ_ALWAYS);
}

/* Data ready and the error bits last until the controller has read from the instrument. */
static void clear_read_status(uint8_t p)
{
    write_status(p, read_status(p) & STATUS_SERVICE_REQUEST);
}

/* ---- output -------------------------------------------------------------------------- */

static void put_char(char c)
{
    gpib_port *q = port();
    uint16_t next = (uint16_t)((q->output_head + 1u) % OUTPUT_SIZE);

    if (next == q->output_tail) {
        report_error(ERROR_OVERFLOW);
        return;
    }
    q->output_added = 1;
    if (gpib.upper_case && c >= 'a' && c <= 'z')
        c = (char)(c - 'a' + 'A');
    q->output[q->output_head] = (uint8_t)c;
    q->output_head = next;
}

static void put_string(const char *text);
static void put_number(uint16_t value);
static void put_line_end(void);

/* The steps of the VARIABLE control since the last reading. */
static void put_knob_count(void)
{
    int16_t count = gpib.knob_count;

    gpib.knob_count = 0;
    if (count < 0)
        put_char('-');
    put_number((uint16_t)(count < 0 ? -count : count));
    put_line_end();
}

static void put_string(const char *text)
{
    while (*text)
        put_char(*text++);
}

#define READING_TEXT_SIZE 24u

static void put_line_end(void)
{
    put_string("\r\n");
}

static void put_reading(uint8_t index)
{
    char computed[READING_TEXT_SIZE] = "";
    const char *text;

    if (index >= READING_RECEIVED_TONE_FIRST && index <= READING_RECEIVED_TONE_LAST) {
        tones_received_text((uint8_t)(index - READING_RECEIVED_TONE_FIRST), computed);
        text = computed;
    } else if (index == READING_TONE_STANDARD) {
        text = tones_standard_name();
    } else if (index >= READING_RF_FREQ_INC && index <= READING_MOD_LEVEL_INC) {
        app_format_increment(index, computed);
        text = computed;
    } else {
        text = readings_get(index);
    }
    put_string(*text ? text : "NULL");
}

static void set_end_byte(uint8_t end_byte)
{
    gpib.end_byte = end_byte;
    hal_write(REG_EOS, end_byte);
}

static void beep(void)
{
    uint8_t range = meter_range_register();
    uint8_t filter = (uint8_t)(meter_filter_register() | BEEP_FILTER_BASE);

    hal_write(REG_RANGE_E3E, (uint8_t)(range | BEEP_ROUTE_BITS));
    for (uint8_t i = 0; i < BEEP_TOGGLES; i++) {
        filter ^= BEEP_SWITCH_BIT;
        hal_write(REG_AF_FILTER, filter);
        hal_delay_us(BEEP_HALF_PERIOD_US);
    }
    hal_write(REG_RANGE_E3E, range);
    hal_write(REG_AF_FILTER, meter_filter_register());
}

static void draw_boxes(uint8_t pattern, uint8_t length)
{
    uint8_t width = length & BX_LENGTH_MASK;
    uint8_t text_col = (uint8_t)(SCREEN_COLS - 2u - width);

    if (length & BX_CLEAR)
        screen_clear();
    for (uint8_t i = 0; i < BOX_POSITIONS; i++)
        if (pattern & (1u << i))
            screen_softkey_box(i, width);
    if ((length & BX_CONTINUE) && width >= BX_CONTINUE_MIN)
        screen_print(text_col, BX_CONTINUE_POSITION * ROW_PER_BOX + 1u, "CONTINUE");
    if ((length & BX_RETURN) && width >= BX_RETURN_MIN)
        screen_print(text_col, BX_RETURN_POSITION * ROW_PER_BOX + 1u, "RETURN");
}

void gpib_note_knob(int32_t steps)
{
    int32_t count = gpib.knob_count + steps;

    gpib.knob_count = (int16_t)(count > INT16_MAX ? INT16_MAX : (count < INT16_MIN ? INT16_MIN : count));
}

static void put_number(uint16_t value)
{
    char digits[6];
    uint8_t count = 0;

    do {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    while (count--)
        put_char(digits[count]);
}

static void put_labelled(const char *label, uint8_t index)
{
    put_string(label);
    put_reading(index);
    put_line_end();
}

/* The whole page of settings and readings, RD39. */
static void put_page(void)
{
    uint8_t transmit = app_is_transmit();

    put_string(transmit ? "    TRANSMITTER TEST\r\n    ----------------\r\n" : "     RECEIVER TEST\r\n     -------------\r\n");
    put_line_end();
    put_string("SETTINGS\r\n--------\r\n");
    put_line_end();
    if (transmit) {
        put_labelled(" AF FREQ:", READING_AF_GEN_FREQ);
        put_labelled("   LEVEL:", READING_AF_GEN_LEVEL);
    } else {
        put_labelled("GEN FREQ:", READING_GEN_FREQ);
        put_labelled("   LEVEL:", READING_GEN_LEVEL);
        put_labelled("MOD FREQ:", READING_MOD_SET_FREQ);
        put_labelled("   LEVEL:", READING_MOD_SET_LEVEL);
    }
    put_labelled("  FILTER:", READING_FILTER);
    put_string("\r\nREADINGS\r\n--------\r\n");
    put_line_end();
    if (transmit) {
        put_labelled(app_tx_manual() ? "  OFFSET:" : " TX FREQ:", READING_RF_COUNTER);
        put_labelled("   POWER:", READING_POWER);
        put_labelled("MOD FREQ:", READING_MOD_FREQ);
        put_labelled("   LEVEL:", READING_MOD_LEVEL);
        if (app_distortion_on())
            put_labelled("   DISTN:", READING_TX_DISTORTION);
    } else {
        put_labelled("AF VOLTS:", READING_AF_LEVEL);
        put_labelled(" AF FREQ:", READING_AF_FREQ);
        if (app_distortion_on())
            put_labelled("   DISTN:", READING_RX_SECOND);
        else if (app_sinad_mode() == 1u)
            put_labelled("   SINAD:", READING_RX_SECOND);
        else if (app_sinad_mode() == 2u)
            put_labelled("     S-N:", READING_RX_SECOND);
    }
    put_string("\r\n MODEL:..........\r\nSER NO:..........\r\n  DATE:..........\r\n");
    put_line_end();
}

static void put_selftest_results(void)
{
    char text[SELFTEST_TEXT_SIZE];

    for (uint8_t i = 0; selftest_result_text(i, text); i++) {
        put_string(text);
        put_line_end();
    }
}

/* How far the sensitivity search is; while it waits at S9 for the receiver, what has to be put right. */
static void put_search_state(void)
{
    static const char *const names[] = {
        [SENS_OFF] = "OFF",
        [SENS_CHECKING] = "CHECKING",
        [SENS_SEARCHING] = "SEARCHING",
        [SENS_FOUND] = "FOUND",
        [SENS_LIMIT] = "LEVEL LIMIT",
        [SENS_UNSTEADY] = "UNSTEADY",
        [SENS_NO_S9] = "S9 OUTSIDE",
    };
    static const struct {
        uint8_t problem;
        const char *text;
    } problems[] = {
        {SENS_AF_LOW, ",AF LOW"},       {SENS_AF_HIGH, ",AF HIGH"}, {SENS_AF_FREQ, ",FREQ NOT 1kHz"},
        {SENS_RATIO_LOW, ",RATIO LOW"}, {SENS_NO_READING, ",MOD OFF"},
    };

    put_string(names[sens_phase_now()]);
    if (sens_phase_now() == SENS_CHECKING) {
        for (uint8_t i = 0; i < sizeof problems / sizeof problems[0]; i++) {
            if (sens_problems() & problems[i].problem)
                put_string(problems[i].text);
        }
    }
    put_line_end();
}

/* ---- parser helpers ------------------------------------------------------------------ */

static uint8_t is_letter(char c) { return c >= 'A' && c <= 'Z'; }
static uint8_t is_digit(char c) { return c >= '0' && c <= '9'; }
static uint8_t is_separator(char c) { return c == ' ' || c == ',' || c == ';' || c == '\r'; }

/* A '+' is passed over before: number_keys starts at '-'. */
static uint8_t is_number_char(char c)
{
    return c == '/' || c == '-' || c == '.' || is_digit(c);
}

static uint8_t has_more(void) { return line_pos < line_end; }

/* Reads an unsigned number; returns 0 for a missing one, and after a data error for one above 65535. The
 * original counts on from 0 there, so that a typing error could write to another address. */
static uint8_t read_number(uint16_t *value)
{
    uint32_t number = 0;
    uint8_t found = 0;

    *value = 0;
    while (has_more() && (*line_pos == ' '))
        line_pos++;
    while (has_more() && is_digit(*line_pos)) {
        if (number <= UINT16_MAX)
            number = number * 10u + (uint32_t)(*line_pos - '0');
        line_pos++;
        found = 1;
    }
    if (has_more() && (*line_pos == ',' || *line_pos == ';'))
        line_pos++;
    if (number > UINT16_MAX) {
        report_error(ERROR_DATA);
        return 0;
    }
    *value = (uint16_t)number;
    return found;
}

static uint8_t read_single_digit(uint8_t limit, uint8_t *digit)
{
    if (!has_more() || !is_digit(*line_pos)) {
        report_error(ERROR_SYNTAX);
        return 0;
    }
    *digit = (uint8_t)(*line_pos++ - '0');
    if (*digit < limit)
        return 1;
    report_error(ERROR_DATA);
    return 0;
}

/* A number beyond read_number's range, with a sign if signed: up to limit, or its negative. Returns 0 for a
 * missing number or one out of range, after a data error. */
static uint8_t read_wide(int32_t *value, uint8_t is_signed, uint32_t limit)
{
    uint32_t number = 0;
    uint8_t found = 0, negative = 0;

    *value = 0;
    while (has_more() && *line_pos == ' ')
        line_pos++;
    if (is_signed && has_more() && (*line_pos == '-' || *line_pos == '+'))
        negative = *line_pos++ == '-';
    while (has_more() && is_digit(*line_pos)) {
        if (number <= limit)
            number = number * 10u + (uint32_t)(*line_pos - '0');
        line_pos++;
        found = 1;
    }
    if (has_more() && (*line_pos == ',' || *line_pos == ';'))
        line_pos++;
    if (!found || number > limit) {
        report_error(ERROR_DATA);
        return 0;
    }
    *value = negative ? -(int32_t)number : (int32_t)number;
    return 1;
}

/* Skips the data of a command that is accepted but has no function yet. */
static void skip_data(void)
{
    while (has_more() && !is_letter(*line_pos) && *line_pos != ';')
        line_pos++;
}

/* ---- commands ------------------------------------------------------------------------ */

static void press(uint8_t key)
{
    app_command_key(key);
}

static void set_second_reading(uint8_t n)
{
    uint8_t sinad = app_sinad_mode();
    uint8_t default_is_sn = hal_read(PARAM_SN_DEFAULT) != 0;

    switch (n) {
    case 0:
        if (sinad != 0) {
            press(KEY_DISTORTION);
            press(KEY_DISTORTION);
        } else if (app_distortion_on()) {
            press(KEY_DISTORTION);
        }
        break;
    case 1:
        if (sinad == 2u || (sinad == 0u && !default_is_sn)) {
            press(KEY_SINAD_SN);
        } else if (sinad == 0u) {
            press(KEY_SINAD_SN);
            press(KEY_SINAD_SN);
        }
        break;
    case 2:
        if (sinad == 1u || (sinad == 0u && default_is_sn)) {
            press(KEY_SINAD_SN);
        } else if (sinad == 0u) {
            press(KEY_SINAD_SN);
            press(KEY_SINAD_SN);
        }
        break;
    default:
        if (!app_distortion_on())
            press(KEY_DISTORTION);
        break;
    }
}

/*
 * SN and one digit chooses the second reading, as in the original. Any other number is a target in dB for the
 * sensitivity search, which is not in the original: SN12, SN12.5, and SN3.0 for a target of 3 dB.
 */
static void second_reading_command(void)
{
    int32_t target = 0;
    uint8_t digits = 0, has_point = 0, digit;

    if (!has_more() || !is_digit(*line_pos)) {
        report_error(ERROR_SYNTAX);
        return;
    }
    digit = (uint8_t)(*line_pos - '0');
    for (; has_more() && is_digit(*line_pos); line_pos++, digits++) {
        if (target < SENS_TARGET_MAX)
            target = target * 10 + (*line_pos - '0');
    }
    target *= 10;
    if (has_more() && *line_pos == '.') {
        has_point = 1;
        line_pos++;
        if (has_more() && is_digit(*line_pos))
            target += *line_pos++ - '0';
        while (has_more() && is_digit(*line_pos))
            line_pos++; /* beyond 0.1 dB */
    }
    if (digits == 1u && !has_point && digit <= 3u)
        set_second_reading(digit);
    else if (!app_search_sensitivity(target))
        report_error(ERROR_DATA);
}

static void set_filter(uint8_t n)
{
    uint8_t filter = app_filter();

    if (n == 0)
        press(KEY_AF_BAND_PASS);
    else if (n == 1 && filter != 1u)
        press(KEY_AF_LOW_PASS);
    else if (n == 2 && filter != 2u)
        press(KEY_AF_LOW_PASS_300);
}

/* IPn: 0 BNC, 1 N socket; in DUPLEX 1 two port, 2 one port. A number that the test on the screen does not have
 * changes nothing. */
static void set_input(uint8_t n)
{
    if (app_is_duplex()) {
        if (n == 0)
            return;
        n--;
    }
    if (n < 2 && app_input_select() != n)
        press(KEY_SELECT);
}

static void read_memory(void)
{
    uint16_t address;

    if (read_number(&address) && address >= MEMORY_READ_START) {
        put_number(hal_read(address));
        put_line_end();
    } else {
        report_error(ERROR_DATA);
    }
}

static void poke_memory(uint8_t max_bytes)
{
    uint16_t address, value;
    uint8_t count = 0, synth_written = 0, refused = 0;

    if (hal_read(PARAM_STORE_DISABLE) || !read_number(&address)) {
        report_error(ERROR_DATA);
        return;
    }
    while (count < max_bytes && read_number(&value) && value < 256u) {
        if (address >= SETTINGS_RAM && address < SETTINGS_RAM_END) {
            gpib.settings_image[address - SETTINGS_RAM] = (uint8_t)value;
            gpib.settings_received = 1;
        } else if (address >= EEPROM_START && address < EEPROM_END) {
            param_set(address, (uint8_t)value);
            refused |= hal_read(address) != value; /* the board keeps calibration data */
        } else {
            hal_write(address, (uint8_t)value);
            screen_register_written(address);
            if (address == REG_SYNTH_DATA)
                synth_written = 1;
        }
        address++;
        count++;
    }
    if (synth_written)
        synth_recover();
    if (refused)
        report_error(ERROR_DATA);
}

static void write_screen(void)
{
    uint16_t col, row;

    if (!read_number(&col) || !read_number(&row) || col >= SCREEN_COLS || row >= SCREEN_ROWS)
        return;
    while (has_more()) {
        char c = *line_pos++;

        if (c == '\r') {
            col = 0;
            if (row + 1u < SCREEN_ROWS)
                row++;
        } else {
            screen_put((uint8_t)col, (uint8_t)row, (uint8_t)c);
            if (col + 1u < SCREEN_COLS)
                col++;
        }
    }
}

/* A string of commands that restores the current settings when sent back. */
static void put_settings(void)
{
    instrument_settings settings = {0};

    app_get_settings(&settings);
    settings_to_image(&settings, gpib.settings_image);
    gpib.settings_received = 0;
    put_string("SE");
    for (uint8_t i = 0; i < SETTINGS_IMAGE_SIZE; i++) {
        if (i % SAVE_LINE_BYTES == 0u) {
            if (i)
                put_char('\n');
            put_string("DU");
            put_number((uint16_t)(SETTINGS_RAM + i));
        }
        put_char(',');
        put_number(gpib.settings_image[i]);
    }
    put_char('\n');
    put_string("RS");
    put_char('\n');
}

/* Undoes CS, WR, BX, DS, SP and BD, and takes over settings received before. */
static void restore_screen(void)
{
    instrument_settings settings = {0};
    uint8_t received = gpib.settings_received;

    screen_set_output(1);
    bargraph_set_hidden(0);
    gpib.suppress_indicators = 0;
    gpib.settings_received = 0;
    if (received)
        settings_from_image(gpib.settings_image, &settings);
    app_return_to_measuring(received ? &settings : NULL);
}

static void reading_command(void)
{
    uint16_t n;

    if (!read_number(&n) || n > READING_SEARCH) {
        report_error(ERROR_DATA);
        return;
    }
    if (n == READING_ALL) {
        put_page();
    } else if (n == READING_SELF_TEST) {
        put_selftest_results();
    } else if (n == READING_SEARCH) {
        put_search_state();
    } else if (n != 0 && n <= READING_LAST_PLAIN) {
        put_reading((uint8_t)n);
        put_line_end();
    }
}

static void put_wide(int32_t value)
{
    char digits[11];
    uint8_t count = 0;
    uint32_t magnitude = value < 0 ? (uint32_t)0 - (uint32_t)value : (uint32_t)value;

    if (value < 0)
        put_char('-');
    do {
        digits[count++] = (char)('0' + magnitude % 10u);
        magnitude /= 10u;
    } while (magnitude);
    while (count--)
        put_char(digits[count]);
}

static void put_hex32(uint32_t value)
{
    for (int8_t shift = 28; shift >= 0; shift -= 4)
        put_char("0123456789ABCDEF"[(value >> shift) & 0xFu]);
}

/*
 * The frequency response correction of the RF generator (response.h), not in the original. FQ gives
 * its state, the number of points and the fingerprints stored and of this instrument; FQn point n.
 */
static void put_response(void)
{
    uint16_t n;
    uint32_t khz;
    int16_t correction;

    if (!read_number(&n)) {
        put_string(response_status_text());
        put_char(',');
        put_wide(response_points());
        put_char(',');
        put_hex32(response_stored_fingerprint());
        put_char(',');
        put_hex32(response_fingerprint());
        put_line_end();
    } else if (n >= 1u && n <= 255u && response_point((uint8_t)(n - 1u), &khz, &correction)) {
        put_wide((int32_t)khz);
        put_char(',');
        put_wide(correction);
        put_line_end();
    } else {
        report_error(ERROR_DATA);
    }
}

/* FA: one point or more of a new table, kHz and 0.01 dB. A wrong one spoils the table until FN. */
static void add_response_points(void)
{
    int32_t khz, correction;

    do {
        if (!read_wide(&khz, 0, RESPONSE_MAX_KHZ) || !read_wide(&correction, 1, 32767u)) {
            response_stage_add(0, 0); /* no point has 0 kHz: spoils the table */
            skip_data();
            return;
        }
        if (!response_stage_add((uint32_t)khz, correction))
            report_error(ERROR_DATA);
    } while (has_more() && is_digit(*line_pos));
}

/* FW and FE write the flash of the board, which stops everything for a moment: only when memory writes
 * are allowed, as for PO. */
static void write_response(uint8_t erase)
{
    uint16_t count = 0;

    if (hal_read(PARAM_STORE_DISABLE)
        || (!erase && (!read_number(&count) || count > 255u || !response_stage_ready((uint8_t)count)))) {
        report_error(ERROR_DATA);
        return;
    }
    if (!(erase ? response_erase() : response_write((uint8_t)count)))
        report_error(ERROR_ABNORMAL); /* the flash did not take it */
    level_correction_changed();
}

/* Commands accepted without effect for now. */
static uint8_t known_unimplemented(char first, char second)
{
    static const char names[] = "ETDTPRRRBEDRUR";

    for (const char *p = names; *p; p += 2) {
        if (p[0] == first && p[1] == second)
            return 1;
    }
    return 0;
}

static void run_command(char first, char second)
{
    uint8_t digit;

    for (uint8_t i = 0; i < sizeof key_commands / sizeof key_commands[0]; i++) {
        if (key_commands[i].first == first && key_commands[i].second == second) {
            press(key_commands[i].key);
            return;
        }
    }

    switch ((uint16_t)((first << 8) | second)) {
    case ('A' << 8) | 'C':
        if (!app_ac_coupled())
            press(KEY_AC_DC);
        break;
    case ('D' << 8) | 'C':
        if (app_ac_coupled())
            press(KEY_AC_DC);
        break;
    case ('F' << 8) | 'I':
        if (read_single_digit(3, &digit))
            set_filter(digit);
        break;
    case ('H' << 8) | 'D':
        if (read_single_digit(2, &digit) && digit != app_held())
            press(KEY_HOLD_DISPLAY);
        break;
    case ('M' << 8) | 'D':
        /* MD0 is modulation off, MD1 on. */
        if (read_single_digit(2, &digit) && (digit == 0) != app_mod_off())
            press(KEY_MOD_ON_OFF);
        break;
    case ('S' << 8) | 'N':
        second_reading_command();
        break;
    case ('I' << 8) | 'P':
        if (read_single_digit(3, &digit))
            set_input(digit);
        break;
    case ('R' << 8) | 'D':
        reading_command();
        break;
    case ('V' << 8) | 'N':
        put_string(VERSION_TEXT);
        put_line_end();
        break;
    case ('E' << 8) | 'R':
        put_number(gpib.last_error);
        put_line_end();
        break;
    case ('S' << 8) | 'Q':
        if (read_single_digit(3, &digit))
            gpib.request_level = digit;
        break;
    case ('E' << 8) | 'V':
        gpib.variable_enabled = 1;
        break;
    case ('D' << 8) | 'V':
        gpib.variable_enabled = 0;
        break;
    case ('S' << 8) | 'P':
        gpib.suppress_indicators = 1;
        break;
    case ('R' << 8) | 'S':
        restore_screen();
        break;
    case ('S' << 8) | 'V':
        put_settings();
        break;
    case ('S' << 8) | 'K':
        port()->key_wanted = 1;
        break;
    case ('P' << 8) | 'E':
        read_memory();
        break;
    case ('P' << 8) | 'O':
        poke_memory(1);
        break;
    case ('D' << 8) | 'U':
        poke_memory(MAX_POKE_BYTES);
        break;
    case ('S' << 8) | 'E':
        param_set(PARAM_STORE_DISABLE, 0);
        break;
    case ('S' << 8) | 'D':
        param_set(PARAM_STORE_DISABLE, 1);
        break;
    case ('P' << 8) | 'G':
        port()->output_head = port()->output_tail;
        if (gpib.current == PORT_BUS)
            gpib.byte_lost = 0;
        clear_read_status(gpib.current);
        break;
    case ('U' << 8) | 'C':
        gpib.upper_case = 1;
        break;
    case ('L' << 8) | 'C':
        gpib.upper_case = 0;
        break;
    case ('P' << 8) | 'D':
    case ('E' << 8) | 'M':
        param_set(PARAM_LEVEL_EMF, first == 'E');
        app_level_type_changed();
        break;
    case ('C' << 8) | 'S':
        screen_clear();
        break;
    case ('W' << 8) | 'R':
        write_screen();
        break;
    case ('D' << 8) | 'S':
        screen_set_output(0);
        break;
    case ('E' << 8) | 'S':
        screen_set_output(1);
        break;
    case ('B' << 8) | 'D': {
        uint16_t hide = 0;

        (void)read_number(&hide);
        bargraph_set_hidden(hide != 0);
        break;
    }
    case ('B' << 8) | 'P':
        beep();
        break;
    case ('B' << 8) | 'X': {
        uint16_t pattern, length;

        if (read_number(&pattern) && read_number(&length))
            draw_boxes((uint8_t)pattern, (uint8_t)length);
        else
            report_error(ERROR_SYNTAX);
        break;
    }
    case ('L' << 8) | 'F':
        set_end_byte(EOS_LF);
        break;
    case ('E' << 8) | 'X':
        set_end_byte(EOS_ETX);
        break;
    case ('T' << 8) | 'F':
        tones_report_numbers(0);
        break;
    case ('T' << 8) | 'E':
        tones_report_numbers(1);
        break;
    case ('R' << 8) | 'V':
        put_knob_count();
        break;
    case ('F' << 8) | 'Q':
        put_response();
        break;
    case ('F' << 8) | 'N':
        response_stage_clear();
        break;
    case ('F' << 8) | 'A':
        add_response_points();
        break;
    case ('F' << 8) | 'W':
        write_response(0);
        break;
    case ('F' << 8) | 'E':
        write_response(1);
        break;
    case ('F' << 8) | 'O':
        if (read_single_digit(2, &digit)) {
            response_enable(digit);
            level_correction_changed();
        }
        break;
    case ('D' << 8) | 'G':
        /* Not in the original: debug messages on the serial port off (0) or on (1). */
        if (read_single_digit(2, &digit))
            hal_debug_output(digit);
        break;
    default:
        if (first == 'X' && second >= 'A' && second <= 'G')
            press(soft_keys[second - 'A']);
        else if (known_unimplemented(first, second))
            skip_data();
        else
            report_error(ERROR_SYNTAX);
        break;
    }
}

/* Runs the line a port has received; replies go back to that port. */
static void run_line(uint8_t p)
{
    gpib_port *q = &gpib.ports[p];

    gpib.current = p;
    q->output_added = 0;
    line_pos = (const char *)q->input;
    line_end = line_pos + q->input_len;

    while (has_more()) {
        char first = *line_pos++;

        hal_alive();
        if (is_separator(first) || first == '+')
            continue;
        if (is_number_char(first)) {
            uint8_t key = number_keys[first - '-'];
            if (key)
                press(key);
            continue;
        }
        if (!is_letter(first) || !has_more() || !is_letter(*line_pos)) {
            report_error(ERROR_SYNTAX); /* and this character is dropped */
            continue;
        }
        run_command(first, *line_pos++);
    }
    if (q->output_added && gpib.end_byte == EOS_ETX)
        put_char((char)EOS_ETX);
    if (q->output_added && q->output_head != q->output_tail)
        report_data_ready();
    q->input_len = 0;
    q->line_ready = 0;
}

/* ---- hardware ------------------------------------------------------------------------ */

static void draw_indicator(uint8_t row, const char *text, uint8_t show)
{
    if (show) {
        screen_print_reverse(INDICATOR_COL, row, text);
    } else {
        for (uint8_t i = 0; i < 3u; i++) {
            screen_put((uint8_t)(INDICATOR_COL + i), row, ' ');
            screen_put((uint8_t)(INDICATOR_COL + i), (uint8_t)(row - 1u), ' ');
        }
    }
}

/* The characters the SK command reports, by key code. */
static const char key_chars[] = "\0AIQ19%\0\0FN\00020*$\0HPW3\x7F=,>DLT4\0/(?EMU5.Z)!GOV6-+;<BJR7\0X\0\0CKS8\0Y#\"";

uint8_t gpib_front_panel_key(uint8_t code)
{
    uint8_t p = active_port();
    gpib_port *q = &gpib.ports[p];

    if (!q->remote)
        return 1;
    if (code == KEY_HELP && !q->lockout) {
        if (p == PORT_BUS) {
            hal_write(REG_AUX, gpib.intel ? AUX_STAY_LOCAL : AUX_RETURN_TO_LOCAL);
        } else {
            q->remote = 0;
            gpib_redraw_indicators();
        }
    }
    if (q->key_wanted && code < sizeof key_chars && key_chars[code]) {
        uint8_t current = gpib.current;

        gpib.current = p;
        q->key_wanted = 0;
        put_char(key_chars[code]);
        put_line_end();
        report_data_ready();
        gpib.current = current;
    }
    return 0;
}

uint8_t gpib_talk_only(void)
{
    return gpib.talk_only;
}

void gpib_print_page(void)
{
    if (gpib.talk_only) {
        uint8_t current = gpib.current;

        gpib.current = PORT_BUS;
        put_page();
        gpib.current = current;
    }
}

/* The entry may come from the front panel, so the port of the last line may not be in charge. */
void gpib_report_entry_error(uint8_t code)
{
    if (in_remote()) {
        uint8_t current = gpib.current;

        gpib.current = active_port();
        gpib.last_error = code;
        report_error(ERROR_NUMERIC_ENTRY);
        gpib.current = current;
    }
}

uint8_t gpib_variable_enabled(void)
{
    return !in_remote() || gpib.variable_enabled;
}

static void draw_local_box(uint8_t show)
{
    if (show) {
        screen_softkey_box(LOCAL_BOX_POSITION, LOCAL_BOX_WIDTH);
        screen_print(LOCAL_TEXT_COL, LOCAL_BOX_TOP_ROW + 1u, "LCL");
    } else {
        for (uint8_t row = LOCAL_BOX_TOP_ROW; row < LOCAL_BOX_TOP_ROW + 3u; row++) {
            for (uint8_t col = LOCAL_BOX_COL; col < SCREEN_COLS; col++)
                screen_put(col, row, ' ');
        }
    }
}

void gpib_redraw_indicators(void)
{
    uint8_t addressed = gpib.addressed && !gpib.serial_open; /* by the controller on the bus */
    uint8_t active = in_remote() || addressed || gpib.request_shown;

    /* The menus have no room for them, as in the original; they come back when the menu closes. */
    if (gpib.suppress_indicators || app_menu_open() || (!active && !gpib.indicators_shown))
        return;
    gpib.indicators_shown = active;
    draw_indicator(INDICATOR_REM_ROW, "REM", active && in_remote());
    draw_indicator(INDICATOR_ADR_ROW, "ADR", active && addressed);
    draw_indicator(INDICATOR_SRQ_ROW, "SRQ", active && gpib.request_shown);
    draw_local_box(active && local_possible());
}

static uint8_t requesting(uint8_t p)
{
    if (p == PORT_BUS && !gpib.present)
        return 0;
    return (read_status(p) & STATUS_SERVICE_REQUEST) != 0;
}

/* SRQ stays on the screen until the controller in charge has polled. */
static void update_request_shown(void)
{
    if (!gpib.request_shown || requesting(active_port()))
        return;
    gpib.request_shown = 0;
    gpib_redraw_indicators();
}

static void reset_port(uint8_t p)
{
    gpib_port *q = &gpib.ports[p];

    q->input_len = 0;
    q->line_ready = 0;
    q->line_too_long = 0;
    q->output_head = q->output_tail = 0;
    q->output_added = 0;
    q->remote = q->lockout = 0;
    q->key_wanted = 0;
    if (p == PORT_SERIAL)
        gpib.serial_status = 0;
    else
        gpib.byte_lost = 0;
}

/* After a chip reset: the address, the mode and the end byte. The last write puts the chip on the bus. */
static void set_up_chip(void)
{
    hal_write(REG_ADDR_MODE, ADDR_MODE_NORMAL);
    hal_write(REG_ADDR, gpib.address);
    hal_write(REG_ADDR, ADDR_DISABLE_SECOND);
    if (gpib.talk_only)
        hal_write(REG_ADDR_MODE, ADDR_MODE_TALK_ONLY);

    hal_write(REG_ISR2, 0); /* polled, so no interrupts */
    hal_write(REG_ISR1, 0);
    hal_write(REG_AUX, AUX_REGISTER_B_SETUP);
    hal_write(REG_AUX, AUX_EOS_MODE);
    hal_write(REG_AUX, AUX_REGISTER_E_SETUP);
    hal_write(REG_EOS, gpib.end_byte);
    hal_write(REG_AUX, AUX_CLEAR);
}

/* gpib.serial_open follows the serial port and is left alone here. */
void gpib_init(void)
{
    for (uint8_t p = 0; p < PORT_COUNT; p++)
        reset_port(p);
    gpib.present = 0;
    gpib.intel = 0;
    gpib.address = 0;
    gpib.upper_case = 0;
    gpib.data_out_ready = 0;
    gpib.addressed = 0;
    gpib.controller = 0;
    gpib.current = PORT_BUS;
    gpib.talk_only = 0;
    gpib.indicators_shown = 0;
    gpib.request_shown = 0;
    gpib.request_level = 0;
    gpib.suppress_indicators = 0;
    gpib.variable_enabled = 0;
    gpib.last_error = 0;
    gpib.settings_received = 0;
    gpib.end_byte = EOS_LF;
    gpib.knob_count = 0;
    screen_set_output(1);
    bargraph_set_hidden(0);

    hal_write(REG_AUX, AUX_RESET);
    hal_write(REG_ADDR_MODE, ADDR_MODE_NORMAL);

    /* The interface is an option: without it these registers do not read back. */
    hal_write(REG_ADDR, 0);
    if (hal_read(REG_ADDR) != 0)
        return;
    hal_write(REG_ADDR, SWITCH_ADDRESS_MASK);
    if (hal_read(REG_ADDR) != SWITCH_ADDRESS_MASK)
        return;
    gpib.present = 1;

    /* As the original tells the two chips apart: only the 8291A shows talk-only mode in this bit. */
    hal_write(REG_ADDR_MODE, ADDR_MODE_TALK_ONLY);
    gpib.intel = (hal_read(REG_ADDR_MODE) & ADDR_MODE_TALK_ONLY) != 0;

    uint8_t switches = (uint8_t)~hal_read(REG_SWITCHES);

    gpib.address = switches & SWITCH_ADDRESS_MASK;
    gpib.upper_case = (switches & 0x3Fu) >= SWITCH_UPPER_CASE_FROM;
    gpib.talk_only = (switches & SWITCH_TALK_ONLY) != 0;
    set_up_chip();
}

/*
 * The uPD7210 can also be a controller, and it becomes one if it reads Take Control (09h) while it is addressed to
 * talk. Serial Poll Disable (19h), which ends every serial poll, turns into that when one data line fails for a moment,
 * such as in a bad connector. From then on nobody on the bus gets through. The instrument is no controller, so it gives
 * the bus back. In the original it stays that way until the controller sends Interface Clear.
 * The status byte and the buffers stay; the instrument is local until it is addressed again.
 */
static void release_bus(void)
{
    uint8_t status = hal_read(REG_SERIAL_POLL); /* the reset clears it */

    hal_write(REG_AUX, AUX_RESET);
    set_up_chip();
    hal_write(REG_SERIAL_POLL, status);
    gpib.controller = 0;
    gpib.data_out_ready = 0;
    gpib.byte_lost = 0;
    gpib.addressed = 0;
    BUS.remote = BUS.lockout = 0;
    gpib_redraw_indicators();
    hal_debug("GPIB: the interface had become the controller, bus released\n");
}

/* A controller that frees the bus itself within the time finds the chip as it was. Not for talk-only mode: there is no
 * controller on the bus then, and an Intel 8291A, which the original knows too, shows that mode in the same bit. */
static void watch_for_control(void)
{
    if (!(hal_read(REG_ADDR_MODE) & ADDR_CONTROLLER)) {
        gpib.controller = 0;
    } else if (!gpib.controller) {
        gpib.controller = 1;
        gpib.controller_since = hal_millis();
    } else if (hal_millis() - gpib.controller_since >= RELEASE_AFTER_MS) {
        release_bus();
    }
}

/* A line too long for the input buffer is dropped as a whole, as in the original: the part that fits could
 * end inside a number and write a wrong value. Unlike the original, the next line is taken again. */
static void end_line(uint8_t p)
{
    gpib_port *q = &gpib.ports[p];

    if (q->line_too_long) {
        q->line_too_long = 0;
        q->input_len = 0;
        return;
    }
    q->line_ready = 1;
}

static void receive_byte(uint8_t p, uint8_t byte)
{
    gpib_port *q = &gpib.ports[p];

    if (byte == TERM_LF || byte == TERM_ETX || byte == TERM_ETB) {
        end_line(p);
        return;
    }
    if (q->input_len < INPUT_SIZE) {
        q->input[q->input_len++] = byte;
    } else if (!q->line_too_long) {
        q->line_too_long = 1;
        gpib.current = p;
        report_error(ERROR_OVERFLOW);
    }
}

/* After an answer the controller stops listening before it takes the talk address away, and what the chip gets meanwhile
 * is lost. It says so, and as in the original the byte is sent again, except for the end of a line. */
static void send_byte(void)
{
    uint8_t again = gpib.byte_lost && gpib.last_sent != EOS_LF && gpib.last_sent != EOS_ETX;

    gpib.byte_lost = 0;
    if (!again) {
        if (BUS.output_tail == BUS.output_head)
            return;
        gpib.last_sent = BUS.output[BUS.output_tail];
        BUS.output_tail = (uint16_t)((BUS.output_tail + 1u) % OUTPUT_SIZE);
        if (BUS.output_tail == BUS.output_head)
            clear_read_status(PORT_BUS);
    }
    gpib.data_out_ready = 0;
    hal_write(REG_DATA, gpib.last_sent);
}

static void poll_bus(void)
{
    uint8_t isr1 = hal_read(REG_ISR1);
    uint8_t isr2 = hal_read(REG_ISR2);

    if (isr1 & ISR1_DATA_IN)
        receive_byte(PORT_BUS, hal_read(REG_DATA));
    if (isr1 & ISR1_END)
        end_line(PORT_BUS);
    if (isr1 & ISR1_DATA_OUT)
        gpib.data_out_ready = 1;
    if ((isr1 & ISR1_ERROR) && !gpib.talk_only)
        gpib.byte_lost = 1;
    if (isr1 & ISR1_DEVICE_CLEAR) {
        BUS.input_len = 0;
        BUS.output_head = BUS.output_tail;
        gpib.byte_lost = 0;
        app_init();
        return;
    }

    if (isr2 & (ISR2_ADDRESS_CHANGE | ISR2_REMOTE_CHANGE | ISR2_LOCKOUT_CHANGE)) {
        gpib.addressed = (hal_read(REG_ADDR_MODE) & ADDR_TALK_OR_LISTEN) != 0;
        BUS.remote = (isr2 & ISR2_REMOTE) != 0;
        BUS.lockout = (isr2 & ISR2_LOCKOUT) != 0;
        gpib_redraw_indicators();
    }
    if (gpib.intel && (isr2 & ISR2_ADDRESS_CHANGE))
        hal_write(REG_AUX, AUX_RETURN_TO_LOCAL); /* or it would stay local when addressed again */

    /* A serial poll withdraws the request in the chip. */
    update_request_shown();

    if (BUS.line_ready)
        run_line(PORT_BUS);

    /* Only an addressed talker may send, otherwise the byte would wait in the chip. The chip also asks for a byte
     * after the last one of an answer. That request ends with the addressing: a byte written for it at the start of
     * the next answer, before the bus is free, would be lost. */
    if (!gpib.talk_only && !(hal_read(REG_ADDR_MODE) & ADDR_TALKER)) {
        gpib.data_out_ready = 0;
    } else if (gpib.data_out_ready) {
        send_byte();
    }
}

/* A program has opened or closed the serial port, or has closed it and opened it again since the
 * last poll. The serial side starts afresh either way, and the screen now shows the state of the
 * port in charge. */
static void serial_changed(uint16_t session)
{
    gpib.serial_session = session;
    gpib.serial_open = session != 0;
    reset_port(PORT_SERIAL);
    gpib.request_shown = requesting(active_port());
    gpib_redraw_indicators();
}

void gpib_serial_session(uint16_t session)
{
    if (session != gpib.serial_session)
        serial_changed(session);
}

void gpib_poll(void)
{
    gpib_serial_session(hal_serial_session());
    if (gpib.present && !gpib.talk_only)
        watch_for_control(); /* also while the board is ignored: the others need the bus */
    if (gpib.present && (!gpib.serial_open || gpib.talk_only))
        poll_bus();
    ar488_poll();
}

/* ---- the serial port ----------------------------------------------------------------- */

void gpib_serial_signal(gpib_serial_event event)
{
    switch (event) {
    case GPIB_SERIAL_LISTEN:
        if (SERIAL.remote)
            return;
        SERIAL.remote = 1;
        break;
    case GPIB_SERIAL_LOCAL:
        if (!SERIAL.remote)
            return;
        SERIAL.remote = 0;
        break;
    case GPIB_SERIAL_LOCKOUT:
        if (SERIAL.lockout)
            return;
        SERIAL.lockout = 1;
        break;
    case GPIB_SERIAL_REN_OFF:
        if (!SERIAL.remote && !SERIAL.lockout)
            return;
        SERIAL.remote = SERIAL.lockout = 0;
        break;
    case GPIB_SERIAL_CLEAR:
        /* As on the bus: the instrument starts again, and is local until addressed again.
         * The GPIB board starts again too, which does not matter while it is ignored. */
        app_init();
        return;
    }
    gpib_redraw_indicators();
}

void gpib_serial_receive(uint8_t byte, uint8_t eoi)
{
    receive_byte(PORT_SERIAL, byte);
    if (eoi)
        end_line(PORT_SERIAL);
    if (SERIAL.line_ready)
        run_line(PORT_SERIAL);
}

int16_t gpib_serial_send(uint8_t *eoi)
{
    uint8_t byte;

    if (SERIAL.output_tail == SERIAL.output_head)
        return -1;
    byte = SERIAL.output[SERIAL.output_tail];
    SERIAL.output_tail = (uint16_t)((SERIAL.output_tail + 1u) % OUTPUT_SIZE);
    if (SERIAL.output_tail == SERIAL.output_head)
        clear_read_status(PORT_SERIAL);
    /* The uPD7210 sends EOI with the EOS byte, comparing 7 bits. */
    *eoi = ((byte ^ gpib.end_byte) & 0x7Fu) == 0;
    return byte;
}

uint8_t gpib_serial_answer_pending(void)
{
    return SERIAL.key_wanted;
}

uint8_t gpib_serial_poll(void)
{
    uint8_t status = gpib.serial_status;

    gpib.serial_status &= (uint8_t)~STATUS_SERVICE_REQUEST;
    update_request_shown();
    return status;
}

uint8_t gpib_serial_requesting(void)
{
    return (gpib.serial_status & STATUS_SERVICE_REQUEST) != 0;
}

uint8_t gpib_serial_address(void)
{
    return gpib.present ? gpib.address : GPIB_SERIAL_ANY_ADDRESS;
}
