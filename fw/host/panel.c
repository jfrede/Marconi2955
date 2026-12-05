/*
 * The front panel of the instrument in a web browser.
 *
 * Usage: panel [--rom FILE] [--eeprom FILE] [--port N]
 *
 * Runs this firmware and, if a ROM image is given, the original one next to it. Both get the
 * same keys, knob steps and input signals, so their screens can be compared. The files are
 * only read: whatever the firmware stores is lost when the program ends.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "../../emu/machine.h"
#include "../app.h"
#include "../hal.h"
#include "../keys.h"

#define DEFAULT_PORT 2955
#define CPU_HZ 5000000u
#define SLICE_CYCLES 20000u       /* both instruments take turns at this rate */
#define POLL_CYCLES 2000u         /* assumed duration of one main loop pass of this firmware */
#define MAX_LAG_CYCLES (CPU_HZ / 5u)

#define KEY_HOLD_CYCLES 200000u
#define KEY_SPACING_CYCLES 300000u /* the original needs a key to be released before the next one */
#define KNOB_SPACING_CYCLES 20000u

#define MAX_CLIENTS 16
#define REQUEST_SIZE 4096
#define QUEUE_SIZE 256u

/* ---- the two instruments ---------------------------------------------------------------- */

static machine ours, original;
static bool have_original;
static uint64_t emulated; /* T-states since the start */

uint8_t hal_read(uint16_t addr) { return ours.cpu.read(&ours, addr); }
void hal_poke(uint16_t addr, uint8_t value) { ours.cpu.write(&ours, addr, value); }
void hal_screen_wait(void) {}
void hal_delay_us(uint16_t us) { ours.cpu.cycles += us * (CPU_HZ / 1000000u); }
void hal_delay_ms(uint16_t ms) { ours.cpu.cycles += ms * (CPU_HZ / 1000u); }
uint32_t hal_millis(void) { return (uint32_t)(ours.cpu.cycles / (CPU_HZ / 1000u)); }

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
        app_knob((int8_t)event.direction);
        next_input_at = emulated + KNOB_SPACING_CYCLES;
    } else {
        if (have_original)
            machine_press_key(&original, event.row, event.col, KEY_HOLD_CYCLES);
        app_key(KEY_CODE(event.row, event.col));
        next_input_at = emulated + KEY_SPACING_CYCLES;
    }
}

static void run_slice(void)
{
    apply_input();
    emulated += SLICE_CYCLES;
    if (have_original)
        machine_run(&original, SLICE_CYCLES);
    while (ours.cpu.cycles < emulated) {
        app_poll();
        ours.cpu.cycles += POLL_CYCLES;
        machine_tick(&ours);
    }
}

/* Runs the instruments up to the present; skips time that was lost, e.g. while suspended. */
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

static void set_rf(uint64_t hz)
{
    machine_set_rf(&ours, hz, hz != 0);
    machine_set_rf(&original, hz, hz != 0);
}

static void set_af(double volts, double notch_volts)
{
    machine *const both[] = {&ours, &original};

    for (int i = 0; i < 2; i++) {
        both[i]->af_model = true;
        both[i]->af_volts = volts;
        both[i]->af_notch_volts = notch_volts;
    }
}

/* ---- web server ------------------------------------------------------------------------- */

typedef struct {
    int fd; /* 0 when the slot is free */
    size_t len;
    char request[REQUEST_SIZE];
} client;

static client clients[MAX_CLIENTS];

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

static void respond(int fd, const char *status, const char *type, const char *body, size_t len)
{
    char header[256];
    int n = snprintf(header, sizeof header,
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     status, type, len);
    send_all(fd, header, (size_t)n);
    send_all(fd, body, len);
}

static void send_page(int fd)
{
    static char page[262144];
    FILE *f = fopen(PANEL_PAGE, "rb");
    if (!f) {
        respond(fd, "500 Internal Server Error", "text/plain", PANEL_PAGE " is missing\n", strlen(PANEL_PAGE " is missing\n"));
        return;
    }
    size_t len = fread(page, 1, sizeof page, f);
    fclose(f);
    respond(fd, "200 OK", "text/html; charset=utf-8", page, len);
}

static char *put_unit(char *out, const char *name, const machine *m)
{
    out += sprintf(out, "{\"name\":\"%s\",\"leds\":%u,\"screen\":\"", name, m->leds);
    for (int row = 0; row < SCREEN_ROWS; row++)
        for (int col = 0; col < SCREEN_COLS; col++)
            out += sprintf(out, "%02x", m->screen[row][col]);
    return out + sprintf(out, "\"}");
}

static void send_state(int fd)
{
    char body[2 * (2 * SCREEN_ROWS * SCREEN_COLS + 128)], *out = body;

    *out++ = '[';
    out = put_unit(out, "ours", &ours);
    if (have_original) {
        *out++ = ',';
        out = put_unit(out, "original", &original);
    }
    *out++ = ']';
    respond(fd, "200 OK", "application/json", body, (size_t)(out - body));
}

static void handle_request(int fd, const char *request)
{
    int a, b;
    unsigned long long hz;
    double volts, notch_volts;

    if (!strncmp(request, "GET / ", 6)) {
        send_page(fd);
        return;
    }
    if (!strncmp(request, "GET /state ", 11)) {
        send_state(fd);
        return;
    }
    if (sscanf(request, "POST /key?%d,%d ", &a, &b) == 2 && a >= 0 && a < 8 && b >= 0 && b < 8) {
        queue_input((input_event){.row = a, .col = b});
    } else if (sscanf(request, "POST /knob?%d ", &a) == 1 && abs(a) <= 100) {
        for (int i = 0; i < abs(a); i++)
            queue_input((input_event){.is_knob = true, .direction = a > 0 ? 1 : -1});
    } else if (sscanf(request, "POST /rf?%llu ", &hz) == 1) {
        set_rf(hz);
    } else if (sscanf(request, "POST /af?%lf,%lf ", &volts, &notch_volts) == 2) {
        set_af(volts, notch_volts);
    } else {
        respond(fd, "404 Not Found", "text/plain", "", 0);
        return;
    }
    respond(fd, "200 OK", "text/plain", "", 0);
}

static void accept_client(int listener)
{
    int fd = accept(listener, NULL, NULL);
    if (fd < 0)
        return;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!clients[i].fd) {
            clients[i].fd = fd;
            clients[i].len = 0;
            return;
        }
    }
    close(fd);
}

static void read_client(client *c)
{
    ssize_t got = recv(c->fd, c->request + c->len, REQUEST_SIZE - 1 - c->len, 0);
    bool done = got <= 0;

    if (got > 0) {
        c->len += (size_t)got;
        c->request[c->len] = 0;
        if (strstr(c->request, "\r\n\r\n")) {
            handle_request(c->fd, c->request);
            done = true;
        } else if (c->len == REQUEST_SIZE - 1) {
            done = true;
        }
    }
    if (done) {
        close(c->fd);
        c->fd = 0;
    }
}

/* Waits a few milliseconds for requests and answers them. */
static void serve(int listener)
{
    struct pollfd fds[MAX_CLIENTS + 1] = {{.fd = listener, .events = POLLIN}};

    for (int i = 0; i < MAX_CLIENTS; i++)
        fds[i + 1] = (struct pollfd){.fd = clients[i].fd ? clients[i].fd : -1, .events = POLLIN};
    if (poll(fds, MAX_CLIENTS + 1, SLICE_CYCLES / (CPU_HZ / 1000u)) <= 0)
        return;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (fds[i + 1].revents)
            read_client(&clients[i]);
    if (fds[0].revents)
        accept_client(listener);
}

static int open_listener(uint16_t port)
{
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(port)};
    int one = 1, fd = socket(AF_INET, SOCK_STREAM, 0);

    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* not reachable from the network */
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (fd < 0 || bind(fd, (struct sockaddr *)&address, sizeof address) || listen(fd, MAX_CLIENTS)) {
        perror("cannot open the port");
        exit(1);
    }
    return fd;
}

int main(int argc, char **argv)
{
    const char *rom = NULL, *eeprom = NULL;
    int port = DEFAULT_PORT;

    for (int i = 1; i < argc; i += 2) {
        if (i + 1 < argc && !strcmp(argv[i], "--rom")) {
            rom = argv[i + 1];
        } else if (i + 1 < argc && !strcmp(argv[i], "--eeprom")) {
            eeprom = argv[i + 1];
        } else if (i + 1 < argc && !strcmp(argv[i], "--port")) {
            port = atoi(argv[i + 1]);
        } else {
            fprintf(stderr, "usage: %s [--rom FILE] [--eeprom FILE] [--port N]\n", argv[0]);
            return 1;
        }
    }

    machine_init(&ours);
    machine_init(&original);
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

    int listener = open_listener((uint16_t)port);
    printf("Front panel: http://localhost:%d/  (Ctrl+C ends)\n", port);
    fflush(stdout);

    app_power_on();
    for (;;) {
        serve(listener);
        catch_up();
    }
}
