/*
 * The serial port behaves like an AR488 GPIB adapter (which follows the Prologix GPIB-USB
 * controller) in controller mode, with this instrument as the one device on its bus. Programs
 * written for such an adapter work on the serial port unchanged: a line that starts with ++ is
 * a command for the adapter, any other line goes to the instrument as GPIB data, and ++read,
 * or ++auto, brings back the instrument's answer.
 *
 * The host gets the same bytes as through an AR488 and the GPIB board, and the same replies to
 * the ++ commands, with these differences:
 * - A read that can get no answer ends at once instead of after the read time-out. Either way
 *   it returns nothing. A read waits for its time-out only while SK waits for a key.
 * - Only controller mode. ++savecfg answers "EEPROM not supported.", so the settings are the
 *   defaults whenever the port has been opened.
 * - ++addr takes address 0 too. The adapter has no address of its own on this bus, while an
 *   AR488 refuses its controller address, which is 0 by default.
 * - The commands that only make sense with more devices or with the adapter's own hardware
 *   are not there (++fndl, ++ppoll, ++tct, ++send, ++repeat, ++macro, ++id, ++idn, ++help,
 *   ++xdiag, ++flags, ++srqauto, ++setvstr, ++prom, ++lon, ++ton, ++status).
 *
 * Opening or closing the port starts the adapter again, as an AR488 restarts when the port is
 * opened: it releases REN for a moment, so the instrument returns to local. What the host sent
 * and the adapter had not yet taken when the port was closed is dropped.
 *
 * The instrument's side of this bus is in gpib.c (gpib_serial_*).
 */
#include "ar488.h"

#include "gpib.h"
#include "hal.h"

#define LINE_SIZE 128u   /* as in the AR488 */
#define TX_SIZE 512u
#define TX_RESERVE 64u   /* kept free for a reply before the next byte from the host is taken */
#define DROP_PER_POLL 256u /* bytes dropped per call while the port is closed */
#define POLL_TIME_MS 20u   /* after this time the next bytes wait for the next call */
#define MAX_POLL_LIST 15u

#define CHAR_LF 0x0Au
#define CHAR_CR 0x0Du
#define CHAR_ESC 0x1Bu

#define ADDRESS_MAX 30u /* from 0 */
#define SECONDARY_BASE 0x60u
#define SECONDARY_LAST_SHORT 0x1Fu
#define SECONDARY_MAX 0x7Eu
#define NO_SECONDARY 0xFFu
#define DEFAULT_ADDRESS 1u
#define DEFAULT_TIMEOUT_MS 1200u
#define MAX_TIMEOUT_MS 32000u
#define STATUS_SERVICE_REQUEST 0x40u

#define VERSION_TEXT "Marconi 2955 serial GPIB, AR488 compatible, ver. 1"

/* ++eos: the terminator appended to each line for the instrument. */
#define EOS_CR_LF 0u
#define EOS_CR 1u
#define EOS_LF 2u
#define EOS_NONE 3u
#define EOS_MAX EOS_NONE

/* ++eor: what ends a read without a parameter. */
#define EOR_EOI 7u
#define EOR_MAX 7u
static const char *const eor_sequences[EOR_EOI] = {"\r\n", "\r", "\n", "", "\n\r", "\x03", "\r\n\x03"};

#define END_SEQUENCE 0u
#define END_EOI 1u
#define END_CHAR 2u

static struct {
    uint8_t started;
    uint16_t session; /* see hal_serial_session */

    /* the line coming from the host */
    char line[LINE_SIZE + 1u];
    uint8_t length;
    uint8_t escape;       /* the last byte was ESC */
    uint8_t plus_escaped; /* the line starts with an escaped +, so it is data */
    uint8_t continued;    /* the rest of a data line too long for the buffer */
    uint8_t discard;      /* the rest of a command line too long for the buffer */

    /* the settings */
    uint8_t address, secondary;
    uint8_t auto_read, eoi, eos, eor, eot_enable, eot_char;
    uint16_t timeout_ms;
    uint8_t ren, verbose;

    /* the read under way */
    uint8_t reading, continuous, prompt_pending;
    uint8_t end, end_char;           /* as asked for */
    uint8_t read_end;                /* as it applies */
    uint8_t last_eoi;
    uint32_t recent;                 /* the last bytes read, for the end sequence */
    uint32_t last_byte_ms;

    /* bytes for the host */
    uint8_t tx[TX_SIZE];
    uint16_t tx_head, tx_tail;
} ar;

static const char *params;

/* ---- output to the host -------------------------------------------------------------- */

static uint16_t tx_free(void)
{
    return (uint16_t)((ar.tx_tail + TX_SIZE - ar.tx_head - 1u) % TX_SIZE);
}

static void put_byte(uint8_t byte)
{
    if (!tx_free())
        return;
    ar.tx[ar.tx_head] = byte;
    ar.tx_head = (uint16_t)((ar.tx_head + 1u) % TX_SIZE);
}

static void put_text(const char *text)
{
    while (*text)
        put_byte((uint8_t)*text++);
}

static void put_line(const char *text)
{
    put_text(text);
    put_text("\r\n");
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
        put_byte((uint8_t)digits[count]);
}

static void put_number_line(uint16_t value)
{
    put_number(value);
    put_text("\r\n");
}

static void flush(void)
{
    while (ar.tx_tail != ar.tx_head) {
        uint16_t end = ar.tx_head > ar.tx_tail ? ar.tx_head : TX_SIZE;
        uint16_t length = (uint16_t)(end - ar.tx_tail);
        uint16_t taken = hal_serial_write(&ar.tx[ar.tx_tail], length);

        ar.tx_tail = (uint16_t)((ar.tx_tail + taken) % TX_SIZE);
        if (taken < length)
            return;
    }
}

/* ---- the bus --------------------------------------------------------------------------- */

static uint8_t answers_at(uint8_t address)
{
    uint8_t own = gpib_serial_address();

    return own == GPIB_SERIAL_ANY_ADDRESS || own == address;
}

/* The instrument has no secondary address. */
static uint8_t instrument_addressed(void)
{
    return ar.secondary == NO_SECONDARY && answers_at(ar.address);
}

static void set_defaults(void)
{
    ar.address = DEFAULT_ADDRESS;
    ar.secondary = NO_SECONDARY;
    ar.auto_read = 0;
    ar.eoi = 0;
    ar.eos = EOS_CR_LF;
    ar.eor = 0;
    ar.eot_enable = 0;
    ar.eot_char = 0;
    ar.timeout_ms = DEFAULT_TIMEOUT_MS;
}

/* As an AR488 starts: its bus reset releases REN for a moment. */
static void restart(void)
{
    set_defaults();
    ar.verbose = 0;
    ar.length = 0;
    ar.escape = ar.plus_escaped = ar.continued = ar.discard = 0;
    ar.reading = ar.continuous = ar.prompt_pending = 0;
    ar.tx_head = ar.tx_tail = 0;
    gpib_serial_signal(GPIB_SERIAL_REN_OFF);
    ar.ren = 1;
}

/* ---- reading from the instrument ------------------------------------------------------- */

static uint8_t end_reached(uint8_t byte, uint8_t eoi)
{
    const char *sequence = eor_sequences[ar.eor < EOR_EOI ? ar.eor : 0];
    uint32_t expected = 0, mask = 0;

    ar.recent = (ar.recent << 8) | byte;
    if (ar.read_end == END_EOI)
        return eoi;
    if (ar.read_end == END_CHAR)
        return byte == ar.end_char;
    if (!*sequence)
        return 0;
    for (; *sequence; sequence++) {
        expected = (expected << 8) | (uint8_t)*sequence;
        mask = (mask << 8) | 0xFFu;
    }
    return (ar.recent & mask) == expected;
}

static void finish_read(void)
{
    if (ar.last_eoi && ar.eot_enable)
        put_byte(ar.eot_char);
    ar.reading = 0;
    if (ar.prompt_pending) {
        ar.prompt_pending = 0;
        put_text("> ");
    }
}

static void continue_read(void)
{
    while (tx_free() >= 2u) { /* the byte, and the EOT character */
        uint8_t eoi = 0;
        int16_t byte = instrument_addressed() ? gpib_serial_send(&eoi) : -1;

        if (byte < 0) {
            /* The time-out ends a read without a message; nothing can come without SK. */
            if (!instrument_addressed() || !gpib_serial_answer_pending()
                || (uint32_t)(hal_millis() - ar.last_byte_ms) >= ar.timeout_ms)
                finish_read();
            return;
        }
        put_byte((uint8_t)byte);
        ar.last_eoi = eoi;
        ar.last_byte_ms = hal_millis();
        if (end_reached((uint8_t)byte, eoi)) {
            finish_read();
            return;
        }
    }
}

/* With ++eoi 1 or ++eor 7, only EOI ends a read: an end character from ++read, or the ++eor
 * sequence, is then not looked for. The AR488 does the same. */
static void start_read(void)
{
    ar.read_end = (ar.eoi || ar.eor == EOR_EOI) ? END_EOI : ar.end;
    ar.recent = 0;
    ar.last_eoi = 0;
    ar.last_byte_ms = hal_millis();
    ar.reading = 1;
    continue_read();
}

/* ---- data for the instrument ----------------------------------------------------------- */

/* A line, or a part of a line too long for the buffer, goes to the instrument. */
static void send_data(uint8_t complete)
{
    uint8_t cr = complete && (ar.eos == EOS_CR_LF || ar.eos == EOS_CR);
    uint8_t lf = complete && (ar.eos == EOS_CR_LF || ar.eos == EOS_LF);

    if (instrument_addressed()) {
        if (ar.ren)
            gpib_serial_signal(GPIB_SERIAL_LISTEN);
        for (uint8_t i = 0; i < ar.length; i++)
            gpib_serial_receive((uint8_t)ar.line[i], ar.eoi && complete && !cr && !lf && i + 1u == ar.length);
        if (cr)
            gpib_serial_receive(CHAR_CR, ar.eoi && !lf);
        if (lf)
            gpib_serial_receive(CHAR_LF, ar.eoi);
    }
    ar.continued = !complete;
    if (!complete)
        return;
    if (ar.verbose)
        put_text("> "); /* as on an AR488, before the answer of an automatic read */
    if (ar.auto_read == 1u || (ar.auto_read == 2u && ar.length && ar.line[ar.length - 1u] == '?')) {
        ar.end = END_SEQUENCE;
        start_read();
    }
}

/* ---- ++ commands ----------------------------------------------------------------------- */

static uint8_t is_space(char c) { return c == ' ' || c == '\t'; }
static uint8_t is_separator(char c) { return is_space(c) || c == ','; }

static const char *skip_separators(const char *p)
{
    while (is_separator(*p))
        p++;
    return p;
}

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

/* Whether the text starts with this word, followed by a separator or the end. */
static uint8_t is_word(const char *text, const char *word)
{
    while (*word)
        if (lower(*text++) != *word++)
            return 0;
    return !*text || is_separator(*text);
}

static int8_t digit_value(char c, uint8_t base)
{
    c = lower(c);
    if (c >= '0' && c <= '9')
        return (int8_t)(c - '0');
    if (base == 16u && c >= 'a' && c <= 'f')
        return (int8_t)(c - 'a' + 10);
    return -1;
}

/* Reads a decimal number, or with hex also one written 0x..; returns NULL if there is none. */
static const char *read_number(const char *p, uint16_t *value, uint8_t hex)
{
    uint32_t v = 0;
    uint8_t base = 10, digits = 0;
    int8_t d;

    p = skip_separators(p);
    if (hex && p[0] == '0' && lower(p[1]) == 'x') {
        base = 16;
        p += 2;
    }
    for (; (d = digit_value(*p, base)) >= 0; p++, digits++) {
        v = v * base + (uint8_t)d;
        if (v > 0xFFFFu)
            return 0;
    }
    if (!digits || (*p && !is_separator(*p)))
        return 0;
    *value = (uint16_t)v;
    return p;
}

static void invalid(void)
{
    put_line("Invalid parameter");
}

/* Without a parameter the setting is printed; returns 1 with a new value in range. */
static uint8_t query_or_set(uint16_t current, uint16_t max, uint16_t *value)
{
    const char *end;

    if (!*params) {
        put_number_line(current);
        return 0;
    }
    end = read_number(params, value, 0);
    if (!end || *skip_separators(end) || *value > max) {
        invalid();
        return 0;
    }
    return 1;
}

static void command_addr(void)
{
    uint16_t primary, secondary = NO_SECONDARY;
    const char *p;

    if (!*params) {
        put_number(ar.address);
        if (ar.secondary != NO_SECONDARY) {
            put_byte(',');
            put_number(ar.secondary);
        }
        put_text("\r\n");
        return;
    }
    p = read_number(params, &primary, 0);
    if (p && *skip_separators(p)) {
        p = read_number(p, &secondary, 0);
        if (secondary <= SECONDARY_LAST_SHORT)
            secondary = (uint16_t)(secondary + SECONDARY_BASE);
        if (p && (secondary < SECONDARY_BASE || secondary > SECONDARY_MAX))
            p = 0;
    }
    if (!p || *skip_separators(p) || primary > ADDRESS_MAX) {
        invalid();
        return;
    }
    ar.address = (uint8_t)primary;
    ar.secondary = (uint8_t)secondary;
}

static void command_auto(void)
{
    uint16_t value;

    if (query_or_set(ar.auto_read, 3, &value))
        ar.auto_read = (uint8_t)value;
}

static void command_clr(void)
{
    if (instrument_addressed())
        gpib_serial_signal(GPIB_SERIAL_CLEAR);
}

static void command_dcl(void)
{
    gpib_serial_signal(GPIB_SERIAL_CLEAR);
}

static void command_default(void)
{
    set_defaults();
}

static void command_eoi(void)
{
    uint16_t value;

    if (query_or_set(ar.eoi, 1, &value))
        ar.eoi = (uint8_t)value;
}

static void command_eor(void)
{
    uint16_t value;

    if (query_or_set(ar.eor, EOR_MAX, &value))
        ar.eor = (uint8_t)value;
}

static void command_eos(void)
{
    uint16_t value;

    if (query_or_set(ar.eos, EOS_MAX, &value))
        ar.eos = (uint8_t)value;
}

static void command_eot_char(void)
{
    uint16_t value;

    if (query_or_set(ar.eot_char, 255, &value))
        ar.eot_char = (uint8_t)value;
}

static void command_eot_enable(void)
{
    uint16_t value;

    if (query_or_set(ar.eot_enable, 1, &value))
        ar.eot_enable = (uint8_t)value;
}

/* Needs REN. Without "all", only the addressed instrument; it goes to remote too. */
static void command_llo(void)
{
    if (!ar.ren)
        return;
    if (is_word(params, "all")) {
        gpib_serial_signal(GPIB_SERIAL_LOCKOUT);
    } else if (instrument_addressed()) {
        gpib_serial_signal(GPIB_SERIAL_LISTEN);
        gpib_serial_signal(GPIB_SERIAL_LOCKOUT);
    }
}

/* Go To Local to the addressed instrument; "all" releases REN for a moment. */
static void command_loc(void)
{
    if (!ar.ren)
        return;
    if (is_word(params, "all"))
        gpib_serial_signal(GPIB_SERIAL_REN_OFF);
    else if (instrument_addressed())
        gpib_serial_signal(GPIB_SERIAL_LOCAL);
}

/* Controller mode only. */
static void command_mode(void)
{
    uint16_t value;

    if (query_or_set(1, 1, &value) && value != 1u)
        invalid();
}

static void command_read(void)
{
    uint16_t end_char = 0;
    const char *p;

    ar.end = END_SEQUENCE;
    if (*params) {
        if (is_word(params, "eoi")) {
            ar.end = END_EOI;
        } else {
            p = read_number(params, &end_char, 1);
            if (!p || *skip_separators(p) || end_char > 0xFFu) {
                invalid();
                return;
            }
            ar.end = END_CHAR;
        }
    }
    ar.end_char = (uint8_t)end_char;
    ar.continuous = ar.auto_read == 3u;
    start_read();
}

static void command_read_tmo_ms(void)
{
    uint16_t value;

    if (query_or_set(ar.timeout_ms, MAX_TIMEOUT_MS, &value))
        ar.timeout_ms = value;
}

static void command_ren(void)
{
    uint16_t value;

    if (query_or_set(ar.ren, 1, &value)) {
        ar.ren = (uint8_t)value;
        if (!ar.ren)
            gpib_serial_signal(GPIB_SERIAL_REN_OFF);
    }
}

static void command_rst(void)
{
    restart();
}

static void command_savecfg(void)
{
    put_line("EEPROM not supported.");
}

static uint8_t own_address(void)
{
    uint8_t own = gpib_serial_address();

    return own == GPIB_SERIAL_ANY_ADDRESS ? ar.address : own;
}

static void put_request(uint8_t address, uint8_t status)
{
    put_text("SRQ:");
    put_number(address);
    put_byte(',');
    put_number_line(status);
}

/* One address answers with the status byte; a list or "all" names the first device that
 * requests service. */
static void command_spoll(void)
{
    uint16_t list[MAX_POLL_LIST];
    uint8_t count = 0, status;
    const char *p = params;

    if (!*p) {
        if (instrument_addressed())
            put_number_line(gpib_serial_poll());
        return;
    }
    if (is_word(p, "all")) {
        status = gpib_serial_poll();
        if (status & STATUS_SERVICE_REQUEST)
            put_request(own_address(), status);
        put_text("\r\n");
        return;
    }
    while (*(p = skip_separators(p))) {
        if (count == MAX_POLL_LIST || !(p = read_number(p, &list[count], 0))
            || list[count] > ADDRESS_MAX) {
            invalid();
            return;
        }
        count++;
    }
    for (uint8_t i = 0; i < count; i++) {
        if (!answers_at((uint8_t)list[i]))
            continue;
        status = gpib_serial_poll();
        if (count == 1u)
            put_number_line(status);
        else if (status & STATUS_SERVICE_REQUEST)
            put_request((uint8_t)list[i], status);
        return;
    }
}

static void command_allspoll(void)
{
    params = "all";
    command_spoll();
}

static void command_srq(void)
{
    put_number_line(gpib_serial_requesting());
}

static void command_ver(void)
{
    put_line(VERSION_TEXT);
}

static void command_verbose(void)
{
    ar.verbose = !ar.verbose;
    put_text("Verbose: ");
    put_line(ar.verbose ? "ON" : "OFF");
}

/* IFC, GET, UNL and UNT change nothing in this instrument. */
static void command_nothing(void)
{
}

static const struct {
    const char *name;
    void (*run)(void);
} commands[] = {
    {"addr", command_addr},
    {"allspoll", command_allspoll},
    {"auto", command_auto},
    {"clr", command_clr},
    {"dcl", command_dcl},
    {"default", command_default},
    {"eoi", command_eoi},
    {"eor", command_eor},
    {"eos", command_eos},
    {"eot_char", command_eot_char},
    {"eot_enable", command_eot_enable},
    {"ifc", command_nothing},
    {"llo", command_llo},
    {"loc", command_loc},
    {"mode", command_mode},
    {"read", command_read},
    {"read_tmo_ms", command_read_tmo_ms},
    {"ren", command_ren},
    {"rst", command_rst},
    {"savecfg", command_savecfg},
    {"spoll", command_spoll},
    {"srq", command_srq},
    {"trg", command_nothing},
    {"unl", command_nothing},
    {"unt", command_nothing},
    {"ver", command_ver},
    {"verbose", command_verbose},
};

static void run_command(void)
{
    char *p = ar.line + 2;
    const char *name;
    uint8_t found = 0;

    ar.line[ar.length] = 0;
    ar.continuous = 0;
    while (is_space(*p))
        p++;
    name = p;
    while (*p && !is_space(*p))
        p++;
    if (*p)
        *p++ = 0;
    params = skip_separators(p);
    if (ar.verbose)
        put_text("\r\n"); /* the echo has only the CR that ended the line */

    if (name[0] == '!' && !name[1]) {
        found = 1; /* only stops a continuous read */
    } else {
        for (uint8_t i = 0; i < sizeof commands / sizeof commands[0]; i++) {
            if (is_word(name, commands[i].name)) {
                commands[i].run();
                found = 1;
                break;
            }
        }
    }
    if (!found)
        put_line("Unrecognized command");
    if (ar.verbose) {
        if (ar.reading)
            ar.prompt_pending = 1;
        else
            put_text("> ");
    }
}

/* ---- lines from the host --------------------------------------------------------------- */

/* As on an AR488, a line of only "++" is data. */
static uint8_t line_is_command(void)
{
    return !ar.continued && !ar.plus_escaped && ar.length > 2u && ar.line[0] == '+' && ar.line[1] == '+';
}

static void end_line(uint8_t complete)
{
    if (line_is_command()) {
        if (complete) {
            run_command();
        } else {
            ar.discard = 1;
            if (ar.verbose)
                put_line("ERROR - Command buffer overflow!");
        }
    } else {
        send_data(complete);
    }
    ar.length = 0;
    ar.plus_escaped = 0;
}

/* A full buffer of data goes to the instrument only when more follows: the end of the line may
 * come next, and EOI belongs to its last byte. A command that long is an error at once. */
static void add_byte(uint8_t byte, uint8_t escaped)
{
    if (ar.discard)
        return;
    if (ar.length == LINE_SIZE)
        end_line(0);
    if (escaped && byte == '+' && ar.length < 2u)
        ar.plus_escaped = 1;
    ar.line[ar.length++] = (char)byte;
    if (ar.length == LINE_SIZE && line_is_command())
        end_line(0);
}

/* CR or LF ends a line; ESC makes the next byte (CR, LF, ESC or +) plain data. */
static void take_byte(uint8_t byte)
{
    if (ar.verbose && byte != CHAR_LF)
        put_byte(byte);
    if (ar.escape) {
        ar.escape = 0;
        add_byte(byte, 1);
        return;
    }
    switch (byte) {
    case CHAR_ESC:
        ar.escape = 1;
        break;
    case CHAR_CR:
    case CHAR_LF:
        if (ar.discard) {
            ar.discard = 0;
            ar.length = 0;
        } else if (ar.length || ar.continued) {
            end_line(1);
        } else if (ar.verbose) {
            put_text("\r\n> ");
        }
        break;
    default:
        add_byte(byte, 0);
        break;
    }
}

void ar488_poll(void)
{
    uint16_t session = hal_serial_session();
    uint32_t started_ms = hal_millis();
    int16_t byte;

    gpib_serial_session(session);

    if (!ar.started || session != ar.session) {
        ar.started = 1;
        ar.session = session;
        restart();
    }
    if (!session) {
        /* What the last program sent and never had taken must not run in the next one. */
        for (uint16_t i = 0; i < DROP_PER_POLL && hal_serial_read() >= 0; i++)
            ;
        return;
    }
    if (ar.reading)
        continue_read();
    /* While a read waits for the instrument, the host's next lines wait too. A program that sends
     * without a pause must not keep the instrument from measuring, its keys and its warnings. */
    while (!ar.reading && tx_free() >= TX_RESERVE && (uint32_t)(hal_millis() - started_ms) < POLL_TIME_MS
           && (byte = hal_serial_read()) >= 0)
        take_byte((uint8_t)byte);
    if (!ar.reading && ar.continuous)
        start_read();
    flush();
}
