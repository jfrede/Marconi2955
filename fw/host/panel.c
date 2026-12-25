/*
 * The front panel of the instrument in a web browser.
 *
 * Usage: panel [--rom FILE] [--eeprom FILE] [--state DIR] [--listen ADDRESS] [--port N]
 *              [--sessions N] [--idle SECONDS]
 *
 * Runs this firmware and, if a ROM image is given, the original one next to it. Both get the
 * same keys, knob steps and input signals, so their screens can be compared. The ROM and
 * EEPROM files are only read. Without an EEPROM image, the instruments start with the
 * calibration data of ideal analog parts.
 *
 * The hardware is the real-time model of the emulator (docs/architecture.md): the generator follows
 * what the firmware programs, and reaches the measuring side in one-port duplex and in the self test.
 *
 * Instead of a fixed AF signal, a simulated receiver under test can feed AF INPUT, for the search
 * for a receiver's sensitivity: its SINAD follows this firmware's generator level, its tone the
 * modulation frequency. The original firmware hears the same receiver, at this firmware's level.
 *
 * The SUPPLY switch on the page switches the instrument off and on. A key clicked while it is
 * off is held down while switching on (HELP skips RECALL 00 of this firmware), and let go
 * after a second. The EEPROM and the NOVRAM keep their contents over this. HOLD DISPLAY shows
 * the firmware update notice of the RP2350 board for 30 seconds; keys and knob do nothing to
 * this firmware meanwhile, and then it starts as usual.
 *
 * Without --state, whatever the firmware stores is lost when the browser's instrument ends.
 * With --state, the EEPROM and the NOVRAM of each firmware are kept in that directory, shared
 * by all browsers: an instrument starts with what was saved last, by whichever browser.
 *
 * Every browser gets an instrument of its own: a child process, found again through a cookie.
 * The main process serves the page and hands every other request, with its connection, to the
 * right child. A child that takes no request for --idle seconds is ended, and at most --sessions
 * run at the same time. A child stops emulating while no page asks for its screen.
 * The child itself is the supply: it never runs the firmware, and each switch-on runs the
 * instrument in a new copy of it, so the firmware starts from cleared memory as on the real
 * instrument. While switched off, the child answers the requests itself.
 *
 * By default only this computer can connect (127.0.0.1). For use from the network, put a
 * proxy with TLS and a login in front of it; see docker/README.md.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../../emu/machine.h"
#include "../app.h"
#include "../hal.h"
#include "../keys.h"
#include "../regs.h"
#include "../screen.h"
#include "../settings.h"

#define DEFAULT_ADDRESS "127.0.0.1"
#define DEFAULT_PORT 2955ul
#define DEFAULT_SESSIONS 4ul
#define DEFAULT_IDLE_S 600ul

#define CPU_HZ MACHINE_CPU_HZ
#define SLICE_CYCLES 20000u       /* both instruments take turns at this rate */
#define SLICE_MS ((int)(SLICE_CYCLES / (CPU_HZ / 1000u)))
#define POLL_CYCLES (CPU_HZ / 2500u) /* assumed duration of one main loop pass of this firmware: 0.4 ms */
#define BUS_CYCLES 9u             /* and of each bus access of the RP2350 board: 3.6 us */
#define MAX_LAG_CYCLES (CPU_HZ / 5u)
#define SCATTER_CYCLES (CPU_HZ * 3u / 100u) /* 30 ms: five time constants of the RMS converter */
#define UNWATCHED_MS 2000u        /* no request for this long: the emulation pauses */

#define KEY_HOLD_CYCLES 200000u
#define POWER_ON_HOLD_CYCLES CPU_HZ /* a key held while switching on is let go after 1 s */
#define KEY_SPACING_CYCLES 300000u /* the original needs a key to be released before the next one */
#define KNOB_SPACING_CYCLES 20000u
#define QUEUE_SIZE 256u

#define MAX_SESSIONS 64ul
#define MAX_CLIENTS 64
#define REQUEST_SIZE 8192
#define REQUEST_TIMEOUT_MS 5000u
#define SEND_TIMEOUT_S 2
#define END_GRACE_MS 2000u        /* an ending instrument may save its state this long, then it is killed */

#define MAX_RF_HZ 2e9
#define MAX_RF_WATTS 1000.0
#define MAX_AF_MV 100000.0
#define MIN_AF_HZ 10.0            /* below this the period no longer fits the counter */
#define MIN_RECEIVER_DBM (-160.0) /* the simulated receiver's 12 dB SINAD level */
#define MAX_RECEIVER_DBM 0.0
#define MIN_RECEIVER_SLOPE 0.5
#define MAX_RECEIVER_SLOPE 5.0
#define OUTPUT_MODE_MASK 0x0Fu    /* low nibble of the fine level DAC register: the modulation output */
#define OUTPUT_OFF 7u
#define MAX_AF_HZ 100000.0
#define MAX_SINAD_DB 100.0

#define COOKIE_NAME "m2955"
#define EXIT_SWITCHED_OFF 3       /* how an instrument process tells the supply it was switched off */
#define ID_LEN 32                 /* hex digits of a session id */
#ifndef SIOCOUTQ
#define SIOCOUTQ TIOCOUTQ         /* the same request; glibc has the socket name only in linux/sockios.h */
#endif

/* ---- the two instruments of one child process -------------------------------------------- */

static machine ours, original;
static bool have_original;
static uint64_t emulated;          /* T-states since the start */
static unsigned instrument_number; /* tells the page when a new child answers for it */
static unsigned power_ons;         /* the same for each switch-on */
static char session_id[ID_LEN + 1];

/* The supply switch. In the supply process: the instrument runs; in a running instrument: it
 * is to be switched off after the request at hand. */
static bool powered = true, switching_off;
static int held_row = -1, held_col = -1; /* the key held down while switching on */

uint8_t hal_read(uint16_t addr)
{
    ours.cpu.cycles += BUS_CYCLES;
    return ours.cpu.read(&ours, addr);
}

void hal_poke(uint16_t addr, uint8_t value)
{
    ours.cpu.cycles += BUS_CYCLES;
    ours.cpu.write(&ours, addr, value);
}

void hal_screen_wait(void) {}
void hal_screen_done(void) {}
void hal_delay_us(uint16_t us) { ours.cpu.cycles += (uint64_t)us * CPU_HZ / 1000000u; }
void hal_delay_ms(uint16_t ms) { ours.cpu.cycles += ms * (CPU_HZ / 1000u); }
uint32_t hal_millis(void) { return (uint32_t)(ours.cpu.cycles / (CPU_HZ / 1000u)); }
/* Time passes with every call, so that a loop waiting for it ends. */
uint32_t hal_micros(void) { return (uint32_t)(++ours.cpu.cycles * 10u / (CPU_HZ / 100000u)); }

void hal_alive(void) {}
uint8_t hal_restarted_after_hang(void) { return 0; }

/* The page has no serial port. */
int16_t hal_serial_read(void) { return -1; }
uint16_t hal_serial_write(const uint8_t *data, uint16_t length) { (void)data; return length; }
uint16_t hal_serial_session(void) { return 0; }
void hal_debug_output(uint8_t on) { (void)on; }
void hal_debug(const char *format, ...) { (void)format; }

/* No store of the board here: no frequency response table, and none can be written. */
void hal_store_read(uint16_t offset, uint8_t *data, uint16_t length)
{
    (void)offset;
    memset(data, 0xFF, length);
}
uint8_t hal_store_write(const uint8_t *data, uint16_t length) { (void)data; (void)length; return 0; }

/* While set, our firmware stands still as in the boot loader of the RP2350 board. */
static bool in_boot_loader;

typedef struct {
    bool is_knob;
    int row, col; /* key */
    int direction; /* knob */
} input_event;

static input_event queue[QUEUE_SIZE];
static unsigned queue_head, queue_count;
static uint64_t next_input_at;

static void queue_input(input_event event)
{
    if (queue_count < QUEUE_SIZE)
        queue[(queue_head + queue_count++) % QUEUE_SIZE] = event;
}

static void apply_input(void)
{
    if (!queue_count || emulated < next_input_at)
        return;
    input_event event = queue[queue_head];
    queue_head = (queue_head + 1u) % QUEUE_SIZE;
    queue_count--;

    if (event.is_knob) {
        if (have_original)
            machine_knob(&original, event.direction);
        if (!in_boot_loader)
            app_knob((int8_t)event.direction);
        next_input_at = emulated + KNOB_SPACING_CYCLES;
    } else {
        if (have_original)
            machine_press_key(&original, event.row, event.col, KEY_HOLD_CYCLES);
        if (!in_boot_loader)
            app_key(KEY_CODE(event.row, event.col));
        next_input_at = emulated + KEY_SPACING_CYCLES;
    }
}

/* The simulated receiver under test, while it feeds AF INPUT instead of the fixed signal. */
static bool receiver_on;
static receiver_model receiver;

static bool modulated(const machine *m)
{
    return (m->io[REG_LEVEL_DAC_LOW - IO_BASE] & OUTPUT_MODE_MASK) != OUTPUT_OFF;
}

/* Both instruments hear the receiver at this firmware's generator level. A change of the level, the
 * tone or the modulation (as in an S/N measurement) counts at once. Otherwise the scatter changes
 * every SCATTER_CYCLES: the RMS converter must follow it, or it would average it away. */
static void feed_receiver(machine *m)
{
    static struct {
        uint64_t at;
        double level_dbm, tone_hz;
        bool on, modulated;
    } fed[2];
    size_t i = m == &original;
    instrument_settings now;

    if (!receiver_on) {
        fed[i].on = false;
        return;
    }
    app_get_settings(&now);
    double level_dbm = now.level_tenths / 10.0, tone_hz = now.af_freq / 10.0;
    bool with_tone = modulated(m);

    if (fed[i].on && level_dbm == fed[i].level_dbm && tone_hz == fed[i].tone_hz && with_tone == fed[i].modulated
        && m->cpu.cycles - fed[i].at < SCATTER_CYCLES)
        return;
    fed[i].at = m->cpu.cycles;
    fed[i].level_dbm = level_dbm;
    fed[i].tone_hz = tone_hz;
    fed[i].modulated = with_tone;
    fed[i].on = true;
    machine_set_receiver(m, &receiver, level_dbm, tone_hz, with_tone);
}

static void run_slice(void)
{
    apply_input();
    emulated += SLICE_CYCLES;
    if (have_original) {
        if (!in_boot_loader)
            feed_receiver(&original);
        machine_run(&original, SLICE_CYCLES);
    }
    while (ours.cpu.cycles < emulated) {
        if (!in_boot_loader) {
            feed_receiver(&ours);
            app_poll();
            screen_flush_all(); /* the page reads the screen memory */
        }
        ours.cpu.cycles += POLL_CYCLES;
        machine_tick(&ours);
    }
}

/* Runs the instruments up to the present; skips time that was lost, e.g. while paused. */
static void catch_up(void)
{
    static uint64_t started, skipped;
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * CPU_HZ + (uint64_t)ts.tv_nsec / (1000000000u / CPU_HZ);
    if (!started)
        started = now;
    uint64_t due = now - started - skipped;
    if (due > emulated + MAX_LAG_CYCLES) {
        skipped += due - emulated - MAX_LAG_CYCLES;
        due = emulated + MAX_LAG_CYCLES;
    }
    while (emulated < due)
        run_slice();
}

/* ---- what the instruments keep over power-off, with --state ------------------------------ */

#define NOVRAM_FIRST 0xEC00u
#define NOVRAM_SIZE 0x40u
#define SAVE_INTERVAL_MS 1000u

typedef struct {
    const char *file;
    uint8_t *data;
    size_t size;
    uint8_t saved[sizeof ours.eeprom]; /* as last loaded or saved */
} kept_part;

static uint64_t now_ms(void);

static const char *state_dir;
static kept_part kept[4];
static unsigned kept_count;
static uint64_t last_save_ms;

static void keep(const char *file, uint8_t *data, size_t size)
{
    kept[kept_count++] = (kept_part){.file = file, .data = data, .size = size};
}

static bool state_path(char *out, const char *file)
{
    return (unsigned)snprintf(out, PATH_MAX, "%s/%s", state_dir, file) < PATH_MAX;
}

/* Called in the instrument's process, before it is switched on. A missing file keeps the
 * contents the program started with; a file of the wrong size is reported and left alone. */
static void load_state(void)
{
    if (!state_dir)
        return;
    keep("ours-eeprom.bin", ours.eeprom, sizeof ours.eeprom);
    keep("ours-novram.bin", &ours.io[NOVRAM_FIRST - IO_BASE], NOVRAM_SIZE);
    if (have_original) {
        keep("original-eeprom.bin", original.eeprom, sizeof original.eeprom);
        keep("original-novram.bin", &original.io[NOVRAM_FIRST - IO_BASE], NOVRAM_SIZE);
    }
    for (unsigned i = 0; i < kept_count; i++) {
        kept_part *k = &kept[i];
        char path[PATH_MAX];

        if (state_path(path, k->file) && machine_load(path, k->saved, k->size, true))
            memcpy(k->data, k->saved, k->size);
        else if (!access(path, F_OK))
            printf("ignoring %s: not %zu bytes\n", path, k->size);
        memcpy(k->saved, k->data, k->size);
    }
}

/* Writes a new file and renames it over the old one, so a reader never sees half of it. */
static bool write_state_file(const char *path, const uint8_t *data, size_t size)
{
    char temporary[PATH_MAX];

    if ((unsigned)snprintf(temporary, sizeof temporary, "%s.%ld.tmp", path, (long)getpid()) >= sizeof temporary)
        return false;
    int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return false;
    bool ok = write(fd, data, size) == (ssize_t)size && !fsync(fd);
    ok = !close(fd) && ok && !rename(temporary, path);
    if (!ok)
        unlink(temporary);
    return ok;
}

/* Saves what changed; at most once a second unless now is set. The last save wins. */
static void save_state(bool now)
{
    static bool reported;
    uint64_t t = now_ms();

    if (!state_dir || (!now && t - last_save_ms < SAVE_INTERVAL_MS))
        return;
    last_save_ms = t;
    for (unsigned i = 0; i < kept_count; i++) {
        kept_part *k = &kept[i];
        char path[PATH_MAX];

        if (!memcmp(k->data, k->saved, k->size))
            continue;
        if (state_path(path, k->file) && write_state_file(path, k->data, k->size)) {
            memcpy(k->saved, k->data, k->size);
        } else if (!reported) {
            printf("cannot save %s: %s\n", path, strerror(errno));
            reported = true;
        }
    }
}

/* What the EEPROM and the NOVRAM keep from one switch-on to the next, without --state too:
 * shared memory between the supply and the instruments it runs. */
typedef struct {
    bool valid;
    uint8_t ours_eeprom[sizeof ours.eeprom], ours_novram[NOVRAM_SIZE];
    uint8_t original_eeprom[sizeof original.eeprom], original_novram[NOVRAM_SIZE];
} carried_part;

static carried_part *carried;

static void carry(bool out)
{
    struct {
        uint8_t *kept, *machine;
        size_t size;
    } parts[] = {{carried->ours_eeprom, ours.eeprom, sizeof ours.eeprom},
                 {carried->ours_novram, &ours.io[NOVRAM_FIRST - IO_BASE], NOVRAM_SIZE},
                 {carried->original_eeprom, original.eeprom, sizeof original.eeprom},
                 {carried->original_novram, &original.io[NOVRAM_FIRST - IO_BASE], NOVRAM_SIZE}};

    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        if (out)
            memcpy(parts[i].kept, parts[i].machine, parts[i].size);
        else
            memcpy(parts[i].machine, parts[i].kept, parts[i].size);
    }
}

static void set_rf(uint64_t hz, double watts, bool bnc)
{
    machine_set_rf_input(&ours, hz, watts * 1000.0, bnc);
    machine_set_rf_input(&original, hz, watts * 1000.0, bnc);
}

static void set_af(double volts, double hz, double sinad_db)
{
    machine_set_af_input(&ours, volts, hz, sinad_db);
    machine_set_af_input(&original, volts, hz, sinad_db);
}

static void set_overheat(bool hot)
{
    machine_set_overheat(&ours, hot);
    machine_set_overheat(&original, hot);
}

/* ---- HTTP ------------------------------------------------------------------------------- */

static uint64_t now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void send_all(int fd, const char *data, size_t len)
{
    while (len) {
        ssize_t sent = send(fd, data, len, MSG_NOSIGNAL);
        if (sent <= 0)
            return;
        data += sent;
        len -= (size_t)sent;
    }
}

/* `headers` holds further header lines, each ending in CR LF. */
static void respond(int fd, const char *status, const char *type, const char *headers,
                    const char *body, size_t len)
{
    char head[1024];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                     "%sConnection: close\r\n\r\n",
                     status, type, len, headers);
    if (n < 0 || (size_t)n >= sizeof head)
        return;
    send_all(fd, head, (size_t)n);
    send_all(fd, body, len);
}

static void respond_text(int fd, const char *status, const char *text)
{
    respond(fd, status, "text/plain; charset=utf-8", "", text, strlen(text));
}

/* ---- requests to one instrument (in its child process) --------------------------------- */

static char *put_unit(char *out, const char *name, const machine *m)
{
    out += sprintf(out, "{\"name\":\"%s\",\"leds\":%u,\"screen\":\"", name, m->leds);
    for (int row = 0; row < SCREEN_ROWS; row++)
        for (int col = 0; col < SCREEN_COLS; col++)
            out += sprintf(out, "%02x", m->screen[row][col]);
    return out + sprintf(out, "\"}");
}

static void send_state(int fd, const char *headers)
{
    char body[160 + 2 * (2 * SCREEN_ROWS * SCREEN_COLS + 128)], *out = body;

    out += sprintf(out, "{\"instrument\":\"%u.%u\",\"power\":%s,\"held\":", instrument_number, power_ons,
                   powered ? "true" : "false");
    out += held_row >= 0 ? sprintf(out, "[%d,%d]", held_row, held_col) : sprintf(out, "null");
    out += sprintf(out, ",\"units\":[");
    out = put_unit(out, "ours", &ours);
    if (have_original) {
        *out++ = ',';
        out = put_unit(out, "original", &original);
    }
    out += sprintf(out, "]}");
    respond(fd, "200 OK", "application/json", headers, body, (size_t)(out - body));
}

/* Reads a number that ends with one of the characters in `ends` and lies in [min, max]. */
static bool read_number(const char **text, const char *ends, double min, double max,
                        bool whole, double *value)
{
    char *end;

    errno = 0;
    double v = strtod(*text, &end);
    if (end == *text || errno || !*end || !strchr(ends, *end) || !(v >= min && v <= max)
        || (whole && v != floor(v)))
        return false;
    *value = v;
    *text = end + 1;
    return true;
}

/* Carries out a key, knob, signal or supply request; false if it is malformed.
 *   /key?ROW,COL  /knob?STEPS  /rf?HZ,WATTS,BNC  /af?MV,HZ,SINAD_DB  /overheat?ON  /power?ON
 *   /receiver?ON,DBM,SLOPE,MV  (a simulated receiver: 12 dB SINAD at DBM, SINAD rise per dB, volume)
 * While switched off, a key is held down for the next switch-on (again: let go), and the knob
 * does nothing. */
static bool apply_request(const char *request)
{
    const char *p;
    double a, b, c;

    if (!strncmp(request, "POST /key?", 10)) {
        p = request + 10;
        if (!read_number(&p, ",", 0, 7, true, &a) || !read_number(&p, " ", 0, 7, true, &b))
            return false;
        if (powered) {
            queue_input((input_event){.row = (int)a, .col = (int)b});
        } else if (held_row == (int)a && held_col == (int)b) {
            held_row = held_col = -1;
        } else {
            held_row = (int)a;
            held_col = (int)b;
        }
    } else if (!strncmp(request, "POST /knob?", 11)) {
        p = request + 11;
        if (!read_number(&p, " ", -100, 100, true, &a))
            return false;
        for (int i = 0; powered && i < abs((int)a); i++)
            queue_input((input_event){.is_knob = true, .direction = a > 0 ? 1 : -1});
    } else if (!strncmp(request, "POST /power?", 12)) {
        p = request + 12;
        if (!read_number(&p, " ", 0, 1, true, &a))
            return false;
        if (powered && a == 0)
            switching_off = true;
        else if (!powered && a == 1)
            powered = true;
    } else if (!strncmp(request, "POST /rf?", 9)) {
        p = request + 9;
        if (!read_number(&p, ",", 0, MAX_RF_HZ, true, &a) || !read_number(&p, ",", 0, MAX_RF_WATTS, false, &b)
            || !read_number(&p, " ", 0, 1, true, &c))
            return false;
        set_rf((uint64_t)a, b, c != 0);
    } else if (!strncmp(request, "POST /af?", 9)) {
        p = request + 9;
        if (!read_number(&p, ",", 0, MAX_AF_MV, false, &a) || !read_number(&p, ",", 0, MAX_AF_HZ, false, &b)
            || !read_number(&p, " ", 0, MAX_SINAD_DB, false, &c) || (b != 0 && b < MIN_AF_HZ))
            return false;
        set_af(a / 1000.0, b, c);
    } else if (!strncmp(request, "POST /receiver?", 15)) {
        double mv;

        p = request + 15;
        if (!read_number(&p, ",", 0, 1, true, &a) || !read_number(&p, ",", MIN_RECEIVER_DBM, MAX_RECEIVER_DBM, false, &b)
            || !read_number(&p, ",", MIN_RECEIVER_SLOPE, MAX_RECEIVER_SLOPE, false, &c)
            || !read_number(&p, " ", 0, MAX_AF_MV, false, &mv))
            return false;
        receiver_on = a != 0;
        receiver = (receiver_model){.sens_dbm = b, .slope = c, .af_volts = mv / 1000.0};
    } else if (!strncmp(request, "POST /overheat?", 15)) {
        p = request + 15;
        if (!read_number(&p, " ", 0, 1, true, &a))
            return false;
        set_overheat(a != 0);
    } else {
        return false;
    }
    return true;
}

static void handle_request(int fd, const char *request, const char *headers)
{
    if (!strncmp(request, "GET /state ", 11))
        send_state(fd, headers);
    else if (apply_request(request))
        respond(fd, "200 OK", "text/plain", headers, "", 0);
    else
        respond(fd, "400 Bad Request", "text/plain", headers, "", 0);
}

/* Answers one request passed on by the main process; false once the main process has gone.
 * The message is one flag character ('1': set the session cookie) and the request. */
static bool take_request(int control)
{
    char request[REQUEST_SIZE + 1];
    union {
        struct cmsghdr align;
        char space[CMSG_SPACE(sizeof(int))];
    } passed;
    struct iovec iov = {.iov_base = request, .iov_len = REQUEST_SIZE};
    struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1,
                         .msg_control = passed.space, .msg_controllen = sizeof passed.space};

    ssize_t got = recvmsg(control, &msg, 0);
    if (got < 0)
        return errno == EINTR;
    if (got == 0)
        return false;

    int fd = -1;
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    if (c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS
        && c->cmsg_len == CMSG_LEN(sizeof fd))
        memcpy(&fd, CMSG_DATA(c), sizeof fd);
    if (fd < 0)
        return true;

    request[got] = 0;
    char cookie[128] = "";
    if (request[0] == '1')
        snprintf(cookie, sizeof cookie,
                 "Set-Cookie: " COOKIE_NAME "=%s; Path=/; HttpOnly; SameSite=Strict\r\n",
                 session_id);
    handle_request(fd, request + 1, cookie);
    close(fd);
    return true;
}

/* Switched off: the NOVRAM has stored the settings, which are kept with the EEPROM for the
 * next switch-on. */
static void switch_off(void)
{
    save_state(true);
    if (carried) {
        carry(true);
        carried->valid = true;
    }
    _exit(EXIT_SWITCHED_OFF);
}

static int instrument_control;
static uint64_t last_request_ms;

/* Answers the page and keeps the instruments up to date: until `until_ms`, or for ever with 0. */
static void run_until(uint64_t until_ms)
{
    while (!until_ms || now_ms() < until_ms) {
        bool watched = now_ms() - last_request_ms < UNWATCHED_MS;
        struct pollfd p = {.fd = instrument_control, .events = POLLIN};

        if (!watched)
            save_state(true); /* before waiting: an idle instrument is ended without warning */
        if (poll(&p, 1, watched ? SLICE_MS : -1) > 0) {
            if (!take_request(instrument_control)) {
                save_state(true);
                _exit(0);
            }
            if (switching_off)
                switch_off();
            last_request_ms = now_ms();
        }
        catch_up();
        save_state(false);
    }
}

/* HOLD DISPLAY held while switching on (see app_power_on). The RP2350 board then waits in its
 * USB boot loader for new firmware. Here our firmware stands still for a while with the notice
 * on the screen, ignoring keys and knob, and then starts as after loading. */
#define BOOT_LOADER_MS 30000u

void hal_boot_loader(void)
{
    in_boot_loader = true;
    run_until(now_ms() + BOOT_LOADER_MS);
    in_boot_loader = false;
}

/* The hardware at switch-on, with other random contents each time. Without a signal the discriminator
 * is silent, as measured on one instrument. */
static void start_hardware(machine *m)
{
    machine_set_realtime(m, true, instrument_number << 8 | (power_ons & 0xFFu));
    machine_set_noise(m, 0.0);
    if (held_row >= 0)
        machine_press_key(m, held_row, held_col, POWER_ON_HOLD_CYCLES);
}

/* One switch-on, in a new copy of the supply process. */
static void run_instrument(int control)
{
    instrument_control = control;
    last_request_ms = now_ms();
    if (carried && carried->valid)
        carry(false);
    load_state();
    start_hardware(&ours);
    start_hardware(&original);
    held_row = held_col = -1;
    app_power_on();
    run_until(0);
}

/* The child process of one browser. It answers the requests itself while switched off. */
static void run_supply(int control)
{
    carried = mmap(NULL, sizeof *carried, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (carried == MAP_FAILED)
        carried = NULL; /* then only --state keeps anything */
    for (;;) {
        if (powered) {
            int status = 0;

            power_ons++;
            pid_t pid = fork();
            if (pid == 0)
                run_instrument(control);
            while (pid > 0 && waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            if (pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0)
                _exit(0); /* the main process has gone */
            if (pid < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != EXIT_SWITCHED_OFF)
                printf("instrument failed, switched off\n");
            powered = false;
            held_row = held_col = -1;
        }
        if (!take_request(control))
            _exit(0);
    }
}

/* ---- the main process: connections and sessions ---------------------------------------- */

typedef struct {
    pid_t pid; /* the supply, also the process group of the session; 0 when the slot is free */
    int control; /* -1 once the session ends */
    char id[ID_LEN + 1];
    uint64_t last_used; /* the last request while the child kept up with them */
    uint64_t kill_at;   /* 0 while it runs; when an ending session is killed outright */
} session;

typedef struct {
    int fd; /* -1 when the slot is free */
    size_t len;
    uint64_t opened;
    char request[REQUEST_SIZE];
} client;

static session sessions[MAX_SESSIONS];
static client clients[MAX_CLIENTS];
static int listener = -1;
static unsigned long max_sessions = DEFAULT_SESSIONS, idle_ms = DEFAULT_IDLE_S * 1000ul;
static unsigned instruments_started;

/* The page needs nothing but itself and requests to its own origin. */
static const char PAGE_HEADERS[] =
    "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; "
    "style-src 'unsafe-inline'; connect-src 'self'; img-src data:; base-uri 'none'; "
    "form-action 'none'; frame-ancestors 'none'\r\n"
    "Referrer-Policy: no-referrer\r\n";

static void send_page(int fd)
{
    static char page[262144];
    FILE *f = fopen(PANEL_PAGE, "rb");
    if (!f) {
        respond_text(fd, "500 Internal Server Error", PANEL_PAGE " is missing\n");
        return;
    }
    size_t len = fread(page, 1, sizeof page, f);
    fclose(f);
    respond(fd, "200 OK", "text/html; charset=utf-8", PAGE_HEADERS, page, len);
}

static unsigned running_sessions(void)
{
    unsigned n = 0;

    for (unsigned i = 0; i < MAX_SESSIONS; i++)
        n += sessions[i].pid != 0;
    return n;
}

static void log_sessions(const char *event)
{
    printf("%s; %u of %lu instruments running\n", event, running_sessions(), max_sessions);
}

/*
 * Closing the control socket tells the instrument and the supply to save and end. One that does
 * not, because the firmware hangs, is killed with its whole process group after END_GRACE_MS.
 * The slot stays taken until the supply is gone, and the supply waits for the instrument, so the
 * session counts against --sessions for as long as any of its processes runs.
 */
static void end_session(session *s, const char *why)
{
    if (s->control >= 0)
        close(s->control);
    s->control = -1;
    s->kill_at = now_ms() + END_GRACE_MS;
    log_sessions(why);
}

static void kill_late_sessions(uint64_t now)
{
    for (unsigned i = 0; i < MAX_SESSIONS; i++)
        if (sessions[i].pid && sessions[i].kill_at && now >= sessions[i].kill_at)
            kill(-sessions[i].pid, SIGKILL); /* the supply is not reaped yet: the group is ours */
}

/* Frees the slots of sessions whose supply has ended. */
static void reap_children(void)
{
    pid_t pid;

    while ((pid = waitpid(-1, NULL, WNOHANG)) > 0) {
        for (unsigned i = 0; i < MAX_SESSIONS; i++) {
            if (sessions[i].pid == pid) {
                bool ending = sessions[i].kill_at != 0;

                if (sessions[i].control >= 0)
                    close(sessions[i].control);
                sessions[i].pid = 0;
                log_sessions(ending ? "instrument ended" : "instrument stopped by itself");
            }
        }
    }
}

static session *find_session(const char *id)
{
    for (unsigned i = 0; i < MAX_SESSIONS; i++)
        if (sessions[i].pid && !sessions[i].kill_at && !strcmp(sessions[i].id, id))
            return &sessions[i];
    return NULL;
}

/* Starts an instrument for a browser; NULL if all are in use or the system refuses. */
static session *start_session(const char *id)
{
    session *s = NULL;
    int pair[2];

    for (unsigned i = 0; i < MAX_SESSIONS && !s; i++)
        if (!sessions[i].pid)
            s = &sessions[i];
    if (!s || running_sessions() >= max_sessions || socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair))
        return NULL;

    unsigned number = ++instruments_started;
    pid_t pid = fork();
    if (pid < 0) {
        close(pair[0]);
        close(pair[1]);
        return NULL;
    }
    if (pid == 0) {
        /* A process group of its own, so that ending the session can reach the instrument too. */
        setpgid(0, 0);
        /* The child keeps nothing of the main process but its own end of the pair. */
        close(listener);
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (clients[i].fd >= 0)
                close(clients[i].fd);
        for (unsigned i = 0; i < MAX_SESSIONS; i++)
            if (sessions[i].pid && sessions[i].control >= 0)
                close(sessions[i].control);
        close(pair[0]);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        instrument_number = number;
        memcpy(session_id, id, sizeof session_id);
        run_supply(pair[1]);
    }

    setpgid(pid, pid); /* the child does the same; whichever runs first */
    close(pair[1]);
    fcntl(pair[0], F_SETFL, O_NONBLOCK); /* a stuck child must not stop the main process */
    s->pid = pid;
    s->control = pair[0];
    memcpy(s->id, id, sizeof s->id);
    s->last_used = now_ms();
    s->kill_at = 0;
    log_sessions("instrument started");
    return s;
}

/* Bytes of earlier requests that the child has not taken from its socket yet. */
static int pending_bytes(const session *s)
{
    int pending = 0;

    return ioctl(s->control, SIOCOUTQ, &pending) == 0 ? pending : 0;
}

/* Passes the request and its connection to the child. */
static bool hand_over(const session *s, const client *c, bool set_cookie)
{
    char flag = set_cookie ? '1' : '0';
    struct iovec iov[2] = {{.iov_base = &flag, .iov_len = 1},
                           {.iov_base = (void *)c->request, .iov_len = c->len}};
    union {
        struct cmsghdr align;
        char space[CMSG_SPACE(sizeof(int))];
    } passed;
    struct msghdr msg = {.msg_iov = iov, .msg_iovlen = 2,
                         .msg_control = passed.space, .msg_controllen = sizeof passed.space};

    memset(&passed, 0, sizeof passed);
    struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof c->fd);
    memcpy(CMSG_DATA(cm), &c->fd, sizeof c->fd);
    return sendmsg(s->control, &msg, MSG_NOSIGNAL) >= 0;
}

/* Finds the session cookie among the request headers; false if it is missing or malformed. */
static bool find_cookie(const char *request, char id[ID_LEN + 1])
{
    static const char name[] = COOKIE_NAME "=";

    for (const char *line = strstr(request, "\r\n"); line; line = strstr(line + 2, "\r\n")) {
        const char *p = line + 2;
        if (*p == '\r' || !*p)
            break; /* end of the headers */
        if (strncasecmp(p, "Cookie:", 7))
            continue;
        for (p += 7; *p && *p != '\r'; p++) {
            if ((p[-1] == ':' || p[-1] == ' ' || p[-1] == ';') && !strncmp(p, name, sizeof name - 1)) {
                const char *value = p + sizeof name - 1;
                size_t n = strspn(value, "0123456789abcdef");
                if (n == ID_LEN && (value[n] == ';' || value[n] == ' ' || value[n] == '\r')) {
                    memcpy(id, value, ID_LEN);
                    id[ID_LEN] = 0;
                    return true;
                }
            }
        }
    }
    return false;
}

static bool make_id(char id[ID_LEN + 1])
{
    unsigned char bytes[ID_LEN / 2];

    if (getrandom(bytes, sizeof bytes, 0) != (ssize_t)sizeof bytes)
        return false;
    for (size_t i = 0; i < sizeof bytes; i++)
        sprintf(id + 2 * i, "%02x", bytes[i]);
    return true;
}

static bool wants_instrument(const char *request)
{
    static const char *const starts[] = {"GET /state ", "POST /key?", "POST /knob?", "POST /rf?",
                                         "POST /af?", "POST /receiver?", "POST /overheat?", "POST /power?"};

    for (size_t i = 0; i < sizeof starts / sizeof starts[0]; i++)
        if (!strncmp(request, starts[i], strlen(starts[i])))
            return true;
    return false;
}

static void dispatch(const client *c)
{
    char id[ID_LEN + 1];

    if (!strncmp(c->request, "GET / ", 6)) {
        send_page(c->fd);
        return;
    }
    if (!wants_instrument(c->request)) {
        respond_text(c->fd, "404 Not Found", "Not found.\n");
        return;
    }

    /* A browser that comes back after its instrument was switched off keeps its id. */
    bool new_id = !find_cookie(c->request, id);
    if (new_id && !make_id(id)) {
        respond_text(c->fd, "503 Service Unavailable", "No instrument could be started.\n");
        return;
    }
    session *s = find_session(id);
    if (!s && !(s = start_session(id))) {
        char text[128];
        snprintf(text, sizeof text, "All %lu instruments are in use. This page keeps trying.\n",
                 max_sessions);
        respond_text(c->fd, "503 Service Unavailable", text);
        return;
    }
    /* A request counts as use only if the child has taken the ones before it, so that a child
     * that stops reading runs into --idle even while its page keeps asking. */
    bool taken = pending_bytes(s) == 0;

    if (hand_over(s, c, new_id)) {
        if (taken)
            s->last_used = now_ms();
    } else {
        if (errno != EAGAIN && errno != EWOULDBLOCK)
            end_session(s, "instrument lost");
        respond_text(c->fd, "503 Service Unavailable", "The instrument does not answer.\n");
    }
}

static void close_client(client *c)
{
    close(c->fd);
    c->fd = -1;
}

static void accept_client(void)
{
    struct timeval timeout = {.tv_sec = SEND_TIMEOUT_S};
    int fd = accept(listener, NULL, NULL);

    if (fd < 0)
        return;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd < 0) {
            clients[i] = (client){.fd = fd, .opened = now_ms()};
            return;
        }
    }
    close(fd);
}

static void read_client(client *c)
{
    ssize_t got = recv(c->fd, c->request + c->len, REQUEST_SIZE - 1 - c->len, 0);

    if (got <= 0) {
        close_client(c);
        return;
    }
    c->len += (size_t)got;
    c->request[c->len] = 0;
    if (strstr(c->request, "\r\n\r\n")) {
        dispatch(c);
        close_client(c);
    } else if (c->len == REQUEST_SIZE - 1) {
        respond_text(c->fd, "431 Request Header Fields Too Large", "");
        close_client(c);
    }
}

static void serve(void)
{
    for (;;) {
        struct pollfd fds[MAX_CLIENTS + 1];
        bool room = false;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            fds[i + 1] = (struct pollfd){.fd = clients[i].fd, .events = POLLIN};
            room |= clients[i].fd < 0;
        }
        /* Without a free slot, new connections wait in the backlog. */
        fds[0] = (struct pollfd){.fd = room ? listener : -1, .events = POLLIN};

        if (poll(fds, MAX_CLIENTS + 1, 1000) > 0) {
            for (int i = 0; i < MAX_CLIENTS; i++)
                if (fds[i + 1].revents && clients[i].fd >= 0)
                    read_client(&clients[i]);
            if (fds[0].revents)
                accept_client();
        }

        uint64_t now = now_ms();
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (clients[i].fd >= 0 && now - clients[i].opened >= REQUEST_TIMEOUT_MS)
                close_client(&clients[i]);
        for (unsigned i = 0; i < MAX_SESSIONS; i++)
            if (sessions[i].pid && !sessions[i].kill_at && now - sessions[i].last_used >= idle_ms)
                end_session(&sessions[i], "instrument idle, switched off");
        kill_late_sessions(now);
        reap_children();
    }
}

static int open_listener(const char *address, uint16_t port)
{
    struct sockaddr_in where = {.sin_family = AF_INET, .sin_port = htons(port)};
    int one = 1, fd = socket(AF_INET, SOCK_STREAM, 0);

    if (inet_pton(AF_INET, address, &where.sin_addr) != 1) {
        fprintf(stderr, "not an IPv4 address: %s\n", address);
        exit(1);
    }
    if (fd < 0 || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one)
        || bind(fd, (struct sockaddr *)&where, sizeof where) || listen(fd, MAX_CLIENTS)) {
        perror("cannot open the port");
        exit(1);
    }
    return fd;
}

static bool parse_count(const char *text, unsigned long min, unsigned long max, unsigned long *value)
{
    char *end;

    errno = 0;
    unsigned long v = strtoul(text, &end, 10);
    if (text[0] < '0' || text[0] > '9' || *end || errno || v < min || v > max)
        return false;
    *value = v;
    return true;
}

static void stop(int signal_number)
{
    (void)signal_number;
    _exit(0); /* the children notice and end too */
}

int main(int argc, char **argv)
{
    const char *rom = NULL, *eeprom = NULL, *address = DEFAULT_ADDRESS;
    unsigned long port = DEFAULT_PORT, idle_s = DEFAULT_IDLE_S;

    for (int i = 1; i < argc; i += 2) {
        const char *option = argv[i], *value = i + 1 < argc ? argv[i + 1] : NULL;
        bool ok = value != NULL;

        if (ok && !strcmp(option, "--rom"))
            rom = value;
        else if (ok && !strcmp(option, "--eeprom"))
            eeprom = value;
        else if (ok && !strcmp(option, "--state"))
            state_dir = value;
        else if (ok && !strcmp(option, "--listen"))
            address = value;
        else if (ok && !strcmp(option, "--port"))
            ok = parse_count(value, 1, 65535, &port);
        else if (ok && !strcmp(option, "--sessions"))
            ok = parse_count(value, 1, MAX_SESSIONS, &max_sessions);
        else if (ok && !strcmp(option, "--idle"))
            ok = parse_count(value, 1, 7 * 86400ul, &idle_s);
        else
            ok = false;
        if (!ok) {
            fprintf(stderr,
                    "usage: %s [--rom FILE] [--eeprom FILE] [--state DIR] [--listen ADDRESS] [--port N]\n"
                    "          [--sessions N] [--idle SECONDS]\n"
                    "defaults: --listen " DEFAULT_ADDRESS " --port %lu --sessions %lu --idle %lu\n",
                    argv[0], DEFAULT_PORT, DEFAULT_SESSIONS, DEFAULT_IDLE_S);
            return 1;
        }
    }
    idle_ms = idle_s * 1000ul;

    machine_init(&ours);
    machine_init(&original);
    if (!eeprom) {
        machine_ideal_eeprom(&ours);
        machine_ideal_eeprom(&original);
    }
    have_original = rom != NULL;
    if (rom && !machine_load(rom, original.rom, ROM_SIZE, true)) {
        fprintf(stderr, "cannot load ROM image: %s\n", rom);
        return 1;
    }
    if (eeprom && (!machine_load(eeprom, ours.eeprom, sizeof ours.eeprom, true)
                   || !machine_load(eeprom, original.eeprom, sizeof original.eeprom, true))) {
        fprintf(stderr, "cannot load EEPROM image: %s\n", eeprom);
        return 1;
    }
    if (state_dir && access(state_dir, W_OK | X_OK)) {
        fprintf(stderr, "cannot write to the state directory %s: %s\n", state_dir, strerror(errno));
        return 1;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    for (int i = 0; i < MAX_CLIENTS; i++)
        clients[i].fd = -1;

    listener = open_listener(address, (uint16_t)port);
    printf("Front panel: http://%s:%lu/  (up to %lu instruments, Ctrl+C ends)\n",
           address, port, max_sessions);
    serve();
}
