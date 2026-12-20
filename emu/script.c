#include "script.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DRAWING_T (MACHINE_CPU_HZ / 50u)   /* 20 ms: longer than the firmware needs to draw a reading */
#define DRAWING_STEP_T (MACHINE_CPU_HZ / 1000u)

/* Prints EC00-EC3F in the same layout as the GPIB SV command. */
static void print_settings(const machine *m)
{
    for (unsigned a = 0xEC00; a < 0xEC40; a += 16) {
        printf("DU%u", a);
        for (unsigned i = 0; i < 16; i++)
            printf(",%u", m->io[a + i - IO_BASE]);
        printf("\n");
    }
}

/* Prints the character codes of some rows, in hexadecimal. */
static void print_codes(const machine *m, int first, int last)
{
    for (int row = first < 0 ? 0 : first; row <= last && row < SCREEN_ROWS; row++) {
        printf("%2d|", row);
        for (int col = 0; col < SCREEN_COLS; col++)
            printf("%02X", m->screen[row][col]);
        printf("\n");
    }
}

/* Whether a line contains a text. With a tolerance, the last number in the text may be off by that much. */
static bool contains(const char *line, const char *text, double tolerance)
{
    const char *number = text + strlen(text), *unit;
    char *end;

    if (tolerance < 0.0)
        return strstr(line, text) != NULL;
    while (number > text && !isdigit((unsigned char)number[-1]))
        number--;
    while (number > text && strchr("0123456789.-+", number[-1]))
        number--;
    double wanted = strtod(number, &end);
    unit = end;
    if (end == number)
        return false;
    for (; *line; line++) {
        if (strncmp(line, text, (size_t)(number - text)))
            continue;
        double shown = strtod(line + (number - text), &end);
        if (end != line + (number - text) && fabs(shown - wanted) <= tolerance + 1e-9
            && !strncmp(end, unit, strlen(unit)))
            return true;
    }
    return false;
}

/* Looks for a text in a screen row, or in any line of the real-time model's state if row is negative. */
static bool shows(machine *m, int row, const char *text, double tolerance)
{
    char line[256];
    FILE *output = tmpfile();
    bool found = false;

    if (!output)
        return false;
    if (row < 0)
        machine_print_state(m, output);
    else
        machine_print_screen(m, output);
    rewind(output);
    for (int i = 0; !found && fgets(line, sizeof line, output); i++)
        found = (row < 0 || i == row) && contains(line, text, tolerance);
    fclose(output);
    return found;
}

/* "expect ROW|state TEXT [+-TOLERANCE]". The firmware may be drawing the reading at this moment, so a
 * text that is not there gets a little time to appear. */
static script_result expect(machine *m, const char *where, int row, char *text, script_run *run)
{
    char *end = strstr(text, " +-");
    double tolerance = -1.0;
    bool found;

    if (end) {
        tolerance = atof(end + 3);
        *end = '\0';
    }
    found = shows(m, row, text, tolerance);
    for (uint64_t waited = 0; !found && waited < DRAWING_T; waited += DRAWING_STEP_T) {
        run(m, DRAWING_STEP_T);
        found = shows(m, row, text, tolerance);
    }
    if (end)
        *end = ' ';
    if (found)
        return SCRIPT_DONE;
    printf("FAIL: %s%s does not show '%s'\n", row < 0 ? "" : "row ", where, text);
    return SCRIPT_FAILED;
}

/* The rest of the line behind the first words, without the line end and blanks before it. */
static void rest_of_line(const char *line, int words, char *out, size_t size)
{
    line += strspn(line, " \t");
    while (words--) {
        line += strcspn(line, " \t\r\n");
        line += strspn(line, " \t");
    }
    size_t length = strcspn(line, "\r\n");
    while (length && (line[length - 1] == ' ' || line[length - 1] == '\t'))
        length--;
    snprintf(out, size, "%.*s", (int)length, line);
}

script_result script_run_line(machine *m, const char *line, script_run *run)
{
    char cmd[16], where[16], text[128];
    unsigned long long n;
    unsigned seed;
    int a, b;
    double x, y, z;

    if (sscanf(line, "%15s", cmd) != 1 || cmd[0] == '#')
        return SCRIPT_DONE;
    if (!strcmp(cmd, "run") && sscanf(line, "%*s %llu", &n) == 1) {
        run(m, n);
    } else if (!strcmp(cmd, "screen")) {
        machine_print_screen(m, stdout);
    } else if (!strcmp(cmd, "rawscreen") && sscanf(line, "%*s %d %d", &a, &b) == 2) {
        print_codes(m, a, b);
    } else if (!strcmp(cmd, "expect") && sscanf(line, "%*s %15s %c", where, text) == 2
               && (!strcmp(where, "state") || sscanf(where, "%d", &a) == 1)) {
        rest_of_line(line, 2, text, sizeof text);
        return expect(m, where, strcmp(where, "state") ? a : -1, text, run);
    } else if (!strcmp(cmd, "settings")) {
        print_settings(m);
    } else if (!strcmp(cmd, "leds")) {
        printf("leds=%02X\n", m->leds);
    } else if (!strcmp(cmd, "adc") && sscanf(line, "%*s %d %d", &a, &b) == 2 && a >= 0 && a < 4) {
        m->adc[a] = (uint8_t)b;
    } else if (!strcmp(cmd, "status") && sscanf(line, "%*s %i", &a) == 1) {
        m->status_in = (uint8_t)a;
    } else if (!strcmp(cmd, "timer") && sscanf(line, "%*s %d %d", &a, &b) == 2 && a >= 1 && a <= 5) {
        m->timer_hold[a] = (uint16_t)b;
    } else if (!strcmp(cmd, "vin") && sscanf(line, "%*s %lf", &x) == 1) {
        machine_set_af_volts(m, x, sscanf(line, "%*s %*f %lf", &y) == 1 ? y : 0.0);
    } else if (!strcmp(cmd, "afin") && sscanf(line, "%*s %lf %lf %lf", &x, &y, &z) == 3) {
        machine_set_af_input(m, x, y, z);
    } else if (!strcmp(cmd, "receiver") && sscanf(line, "%*s %lf %lf", &x, &y) == 2) {
        machine_set_af_receiver(m, x, y);
    } else if (!strcmp(cmd, "rf")) {
        bool present = sscanf(line, "%*s %llu", &n) == 1;
        machine_set_rf(m, present ? n : 0, present);
    } else if (!strcmp(cmd, "rfin") && (b = sscanf(line, "%*s %llu %lf %d %lf %lf", &n, &x, &a, &y, &z)) >= 3) {
        machine_set_rf_input(m, n, x, a != 0);
        machine_set_rf_modulation(m, b >= 4 ? y : 0.0, b >= 5 ? z : 1000.0);
    } else if (!strcmp(cmd, "noise") && sscanf(line, "%*s %lf", &x) == 1) {
        machine_set_noise(m, x);
    } else if (!strcmp(cmd, "overheat") && sscanf(line, "%*s %d", &a) == 1) {
        machine_set_overheat(m, a != 0);
    } else if (!strcmp(cmd, "ideal")) {
        machine_ideal_eeprom(m);
    } else if (!strcmp(cmd, "remote") && sscanf(line, "%*s %d", &a) == 1) {
        machine_gpib_set_remote(m, a != 0);
    } else if (!strcmp(cmd, "lockout") && sscanf(line, "%*s %d", &a) == 1) {
        machine_gpib_set_lockout(m, a != 0);
    } else if (!strcmp(cmd, "spoll")) {
        printf("SPOLL=%02X\n", machine_gpib_serial_poll(m));
    } else if (!strcmp(cmd, "gpib")) {
        rest_of_line(line, 1, text, sizeof text);
        machine_gpib_send(m, text);
    } else if (!strcmp(cmd, "realtime") && (b = sscanf(line, "%*s %d %u", &a, &seed)) >= 1) {
        machine_set_realtime(m, a != 0, b == 2 ? seed : 1u);
    } else if (!strcmp(cmd, "counter2") && sscanf(line, "%*s %d", &a) == 1 && a >= 0 && a <= GATE_STOPPED_CLOSED) {
        machine_set_gate(m, (gate_state)a);
    } else if (!strcmp(cmd, "bounce") && sscanf(line, "%*s %lf", &x) == 1) {
        machine_set_key_bounce(m, x);
    } else if (!strcmp(cmd, "state")) {
        machine_print_state(m, stdout);
        machine_clear_counts(m);
    } else {
        return SCRIPT_UNKNOWN;
    }
    return SCRIPT_DONE;
}
