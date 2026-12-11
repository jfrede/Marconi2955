/*
 * Runs the firmware modules on the host against the emulator's register model.
 * Usage: test_fw [SCENARIO.scn REFERENCE.screen]
 * With a scenario, replays its key presses and knob steps and compares the
 * settings rows of the screen at every checkpoint with the stored reference.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../emu/machine.h"
#include "../app.h"
#include "../format.h"
#include "../gpib.h"
#include "../hal.h"
#include "../keys.h"
#include "../level.h"
#include "../meter.h"
#include "../readings.h"
#include "../regs.h"
#include "../sensitivity.h"
#include "../settings.h"
#include "../synth.h"
#include "../tx.h"

#define LINE_SIZE 64

static machine m;
static int failures;

uint8_t hal_read(uint16_t addr) { return m.cpu.read(&m, addr); }
static int log_synth;
void hal_poke(uint16_t addr, uint8_t value)
{
    if (log_synth && (addr == REG_SYNTH_BAND || addr == REG_SYNTH_DATA))
        printf("%04X=%02X ", addr, value);
    m.cpu.write(&m, addr, value);
}
void hal_screen_wait(void) {}
void hal_delay_ms(uint16_t ms) { (void)ms; }
void hal_delay_us(uint16_t us) { (void)us; }
uint32_t hal_millis(void) { return (uint32_t)(m.cpu.cycles / 5000u); }

/* The serial port: what the host sends waits in serial_in, what the instrument sends collects in
 * serial_out. */
#define SERIAL_SIZE 4096
static struct {
    uint8_t connected;
    char in[SERIAL_SIZE];
    size_t in_len, in_pos;
    char out[SERIAL_SIZE];
    size_t out_len;
    uint16_t room; /* bytes the host takes per call; 0 for no limit */
} serial;
static uint8_t debug_output_on;

int16_t hal_serial_read(void)
{
    return serial.in_pos < serial.in_len ? (uint8_t)serial.in[serial.in_pos++] : -1;
}

uint16_t hal_serial_write(const uint8_t *data, uint16_t length)
{
    if (serial.room && length > serial.room)
        length = serial.room;
    if (length > SERIAL_SIZE - 1 - serial.out_len)
        length = (uint16_t)(SERIAL_SIZE - 1 - serial.out_len);
    memcpy(serial.out + serial.out_len, data, length);
    serial.out_len += length;
    serial.out[serial.out_len] = 0;
    return length;
}

uint8_t hal_serial_connected(void) { return serial.connected; }
void hal_debug_output(uint8_t on) { debug_output_on = on; }

/* No boot loader here: note the call and what the instrument showed at that moment. */
static int boot_loader_calls;
static uint8_t boot_loader_atten;
static int boot_loader_notice;
void hal_boot_loader(void)
{
    boot_loader_calls++;
    boot_loader_atten = m.io[REG_ATTEN - IO_BASE];
    boot_loader_notice = !memcmp(&m.screen[2][12], "firmware update", 15);
}

/* The RF counter gate runs on the CPU clock, which the host build does not advance. */
static void poll_all(void)
{
    app_poll();
    if (m.rf_gate_at)
        m.rf_gate_at = m.cpu.cycles; /* the gate ends at the next tick */
    /* Whatever the emulator would have timed since the last poll. */
    m.cpu.cycles += 2000;
    machine_tick(&m);
}

static void test_keys(void)
{
    if (keys_scan() != 0) {
        puts("FAIL: key reported with none held");
        failures++;
    }
    for (int row = 0; row < 8; row++) {
        for (int col = 0; col < 8; col++) {
            m.key_row = row;
            m.key_col = col;
            uint8_t code = keys_scan();
            if (code != KEY_CODE(row, col)) {
                printf("FAIL: key %d,%d returned %u\n", row, col, code);
                failures++;
            }
        }
    }
    m.key_row = m.key_col = -1;
}

/* Presses a key and checks the LEDs after the next main loop pass. Expected values are those
 * of the original firmware in the emulator. */
static void check_leds_after(int row, int col, uint8_t expected, const char *what)
{
    if (row >= 0)
        app_key(KEY_CODE(row, col));
    poll_all();
    if (m.leds != expected) {
        printf("FAIL: LEDs %s: %02X, expected %02X\n", what, m.leds, expected);
        failures++;
    }
}

static void test_leds(void)
{
    check_leds_after(-1, 0, 0x30, "RX at start (FM, N socket)");
    check_leds_after(1, 6, 0x28, "RX after SELECT (BNC socket)");
    check_leds_after(0, 0, 0x30, "TX (FM, its own N socket)");
    check_leds_after(4, 5, 0x50, "TX after PM");
    check_leds_after(7, 5, 0x90, "TX after AM");
    check_leds_after(1, 6, 0x88, "TX after SELECT");
    check_leds_after(6, 0, 0x28, "back to RX");
    check_leds_after(0, 1, 0x08, "AUDIO TEST (modulation LEDs off)");
    check_leds_after(6, 0, 0x28, "RX after AUDIO TEST");
    check_leds_after(7, 0, 0x38, "DUPLEX two port");
    check_leds_after(1, 6, 0x30, "DUPLEX one port");
    check_leds_after(4, 5, 0x50, "DUPLEX after the PM key");
    check_leds_after(3, 0, 0x50, "TONES");
    check_leds_after(3, 0, 0x50, "TONES again");
}

/* Presses a key and checks the generator modulation: the fixed 1 kHz source level, the
 * modulation bits of the routing register (with the band bits of 300 MHz) and the output mode.
 * Checked before the main loop runs, because an S/N measurement switches the output off for a while;
 * after a key that changes nothing the output mode is not checked (ANY). */
#define ANY 0xFFu
static void check_modulation_after(int row, int col, uint8_t level, uint8_t routing, uint8_t output,
                                   const char *what)
{
    app_key(KEY_CODE(row, col));
    uint8_t got_level = m.io[REG_MOD_LEVEL - IO_BASE];
    uint8_t got_routing = m.io[REG_ROUTING - IO_BASE] & 0x0Fu;
    uint8_t got_output = m.io[REG_LEVEL_DAC_LOW - IO_BASE] & 0x0Fu;
    if (got_level != level || got_routing != routing || (output != ANY && got_output != output)) {
        printf("FAIL: modulation %s: %02X %X %X, expected %02X %X %X\n", what, got_level, got_routing,
               got_output, level, routing, output);
        failures++;
    }
    poll_all();
}

/* Values from the original firmware for the same settings typed by hand. */
static void test_mod_presets(void)
{
    check_modulation_after(4, 5, 0x8C, 0x6, 4, "PM key: 1 kHz, 3.5 rad");
    check_modulation_after(7, 5, 0x80, 0xB, 3, "AM key: 1 kHz, 50 %");
    app_key(KEY_MOD_ON_OFF);
    check_modulation_after(6, 5, 0x8C, 0xA, 4, "FM key after MOD OFF: 1 kHz, 3.5 kHz, on again");
    app_key(KEY_SET_MOD);
    app_key(KEY_LEVEL);
    check_modulation_after(7, 5, 0x8C, 0xA, ANY, "AM key in SET MOD LEVEL without entry");
    app_key(KEY_2);
    check_modulation_after(4, 5, 0x50, 0x6, 4, "2 PM in SET MOD LEVEL");
    check_modulation_after(6, 5, 0x50, 0x6, ANY, "FM key in SET MOD LEVEL without entry");
    app_key(KEY_RF_GEN);
    check_modulation_after(6, 5, 0x8C, 0xA, 4, "FM key with RF GEN selected");
}

static void read_screen_lines(FILE *f, char lines[][LINE_SIZE], int count);

/* Checks that a screen row, as the emulator prints it, contains the text. */
static void check_row(int row, const char *text, const char *what)
{
    char rows[SCREEN_ROWS][LINE_SIZE];
    FILE *tmp = tmpfile();

    machine_print_screen(&m, tmp);
    rewind(tmp);
    read_screen_lines(tmp, rows, SCREEN_ROWS);
    fclose(tmp);
    if (!strstr(rows[row], text)) {
        printf("FAIL: %s: row %d is '%s', expected '%s'\n", what, row, rows[row], text);
        failures++;
    }
}

static void check_value(long got, long expected, const char *what)
{
    if (got != expected) {
        printf("FAIL: %s: %ld, expected %ld\n", what, got, expected);
        failures++;
    }
}

static void check_text(const char *got, const char *expected, const char *what)
{
    if (strcmp(got, expected)) {
        printf("FAIL: %s: '%s', expected '%s'\n", what, got, expected);
        failures++;
    }
}

static void press(const uint8_t *codes, size_t count)
{
    for (size_t i = 0; i < count; i++)
        app_key(codes[i]);
}

#define PRESS(...) press((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

/* The AF GEN ATTEN accessory on CHANGE PARAMETERS page 2: set like the external attenuators,
 * F7A8 keeps the original's on/off meaning and F691 holds the value. */
static void test_af_attenuator(void)
{
    m.eeprom[0x7A8] = m.eeprom[0x7A9] = 0;
    PRESS(KEY_HOLD_DISPLAY, KEY_RX, KEY_HELP, KEY_BAR_CHART, KEY_SCOPE); /* HOLD closes the TONES menu */
    check_row(5, "AF 600O dBm ACCESSORY", "page 2 first label"); /* the emulator prints the omega as O */
    check_row(9, "OFF", "AF attenuator at start");

    PRESS(KEY_DUPLEX, KEY_6, KEY_DB);
    check_row(9, "6.0dB", "AF attenuator typed");
    check_value(m.eeprom[0x7A8], 1, "F7A8 after 6 dB");
    check_value(m.eeprom[0x691] | m.eeprom[0x692] << 8, 60, "F691 after 6 dB");

    PRESS(KEY_DUPLEX);
    app_knob(1);
    app_knob(-1);
    app_knob(-1);
    PRESS(KEY_DB);
    check_row(9, "4.0dB", "AF attenuator set with the knob");

    /* 100 mV after 20 dB: the generator makes 1 V. */
    PRESS(KEY_DUPLEX, KEY_2, KEY_0, KEY_DB, KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY);
    PRESS(KEY_TX, KEY_AF_GEN, KEY_LEVEL, KEY_1, KEY_0, KEY_0, KEY_KHZ);
    poll_all();
    check_value(tx_duplex_af_level(), 10000, "generator level for 100 mV after 20 dB");
    check_row(14, "a", "AF attenuator mark"); /* the selected level itself is in reverse field */
    check_text(readings_get(READING_AF_GEN_LEVEL), "100.0mV", "AF level shown after 20 dB");

    /* Below 1 mV the level is typed and shown in uV, the increment too. */
    PRESS(KEY_5, KEY_0, KEY_0, KEY_HZ);
    poll_all();
    check_value(tx_duplex_af_level(), 50, "generator level for 500 uV after 20 dB");
    check_text(readings_get(READING_AF_GEN_LEVEL), "500.0uV", "500 uV shown after 20 dB");
    PRESS(KEY_DELTA_INCR, KEY_1, KEY_0, KEY_0, KEY_HZ);
    char inc[16];
    tx_format_af_level_inc(inc);
    check_text(inc, "100.0uV", "level increment after 20 dB");
    PRESS(KEY_LEVEL_UP);
    poll_all();
    check_text(readings_get(READING_AF_GEN_LEVEL), "600.0uV", "500 uV one increment up");

    /* At most 30 dB after AF GEN: 40 is refused and stays typed, the knob stops at 30. */
    PRESS(KEY_HELP, KEY_BAR_CHART, KEY_SCOPE, KEY_DUPLEX, KEY_4, KEY_0, KEY_DB);
    check_value(tx_af_attenuator(), 200, "AF attenuator after 40 dB was refused");
    PRESS(KEY_DELETE, KEY_DELETE, KEY_2, KEY_9, KEY_DB, KEY_DUPLEX);
    app_knob(1);
    app_knob(1);
    app_knob(1);
    PRESS(KEY_DB);
    check_value(tx_af_attenuator(), 300, "AF attenuator knob stops at 30 dB");
    PRESS(KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY);

    /* The screen shows what really leaves: 5 mV needs 158.1 mV, the DAC makes 158 mV. */
    PRESS(KEY_LEVEL, KEY_5, KEY_KHZ);
    poll_all();
    check_value(tx_duplex_af_level(), 1581, "generator level for 5 mV after 30 dB");
    check_text(readings_get(READING_AF_GEN_LEVEL), "5.0mV", "5 mV shown after 30 dB");
    /* 15 uV needs 0.5 mV; the DAC's smallest step of 1 mV gives 31.6 uV. */
    PRESS(KEY_1, KEY_5, KEY_HZ);
    poll_all();
    check_value(tx_duplex_af_level(), 5, "generator level for 15 uV after 30 dB");
    check_text(readings_get(READING_AF_GEN_LEVEL), "31.6uV", "15 uV shown as it leaves after 30 dB");

    PRESS(KEY_HELP, KEY_BAR_CHART, KEY_SCOPE, KEY_DUPLEX, KEY_0, KEY_DB);
    check_row(9, "OFF", "AF attenuator off");
    check_value(m.eeprom[0x7A8], 0, "F7A8 after OFF");

    /* An EEPROM set up by the original firmware: only the flag. */
    m.eeprom[0x7A8] = 1;
    m.eeprom[0x691] = m.eeprom[0x692] = 0;
    check_value(tx_af_attenuator(), 200, "flag alone means the original 20 dB");
    m.eeprom[0x7A8] = m.eeprom[0x691] = m.eeprom[0x692] = 0xFF;
    check_value(tx_af_attenuator(), 0, "an empty EEPROM means no AF attenuator");
    m.eeprom[0x691] = 0x2D;
    m.eeprom[0x692] = 0x01;
    check_value(tx_af_attenuator(), 0, "30.1 dB is out of range, so no AF attenuator");
    m.eeprom[0x691] = 0x2C;
    check_value(tx_af_attenuator(), 300, "30.0 dB is the most");
    m.eeprom[0x7A8] = 0;
    PRESS(KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY, KEY_RX);
    poll_all();
}

/* STORE FUNCTION cycles ON, OFF, RECALL; RECALL starts with the last session after power-on. */
static void test_power_on_recall(void)
{
    char before[24];

    m.eeprom[0x6BB] = 0;
    m.eeprom[0x693] = 0;
    PRESS(KEY_HELP, KEY_BAR_CHART);
    check_row(9, "ON", "STORE FUNCTION at start");
    PRESS(KEY_DUPLEX);
    check_row(9, "OFF", "STORE FUNCTION after one press");
    check_value(m.eeprom[0x6BB], 1, "F6BB in OFF");
    PRESS(KEY_DUPLEX);
    check_row(9, "RECALL", "STORE FUNCTION after two presses");
    check_value(m.eeprom[0x6BB], 0, "F6BB in RECALL");
    check_value(m.eeprom[0x693], 1, "F693 in RECALL");
    PRESS(KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY);

    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_5, KEY_MHZ);
    poll_all();
    snprintf(before, sizeof before, "%s", readings_get(READING_GEN_FREQ));
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_FREQ), before, "RF frequency after power-on with RECALL");

    PRESS(KEY_HELP, KEY_BAR_CHART, KEY_DUPLEX);
    check_row(9, "ON", "STORE FUNCTION after three presses");
    check_value(m.eeprom[0x693], 0, "F693 back in ON");
    PRESS(KEY_HOLD_DISPLAY, KEY_HOLD_DISPLAY);
    app_power_on();
    poll_all();
    if (!strcmp(readings_get(READING_GEN_FREQ), before)) {
        printf("FAIL: power-on with STORE ON kept %s instead of the default\n", before);
        failures++;
    }
}

static bool row_has(int row, const char *text)
{
    char rows[SCREEN_ROWS][LINE_SIZE];
    FILE *tmp = tmpfile();

    machine_print_screen(&m, tmp);
    rewind(tmp);
    read_screen_lines(tmp, rows, SCREEN_ROWS);
    fclose(tmp);
    return strstr(rows[row], text) != NULL;
}

/* FREQ and LEVEL step keys without an increment: amateur bands and S steps. */
static void test_band_and_s_steps(void)
{
    app_init();
    poll_all();

    /* Receiver test, from 300 MHz: the middle of each band, no further than the list goes. */
    PRESS(KEY_FREQ_UP);
    check_text(readings_get(READING_GEN_FREQ), "435.00000MHz", "FREQ up from 300 MHz");
    check_row(3, "|           70CM", "band below the generator frequency");
    PRESS(KEY_FREQ_UP);
    check_text(readings_get(READING_GEN_FREQ), "435.00000MHz", "FREQ up above the last band");
    PRESS(KEY_FREQ_DOWN, KEY_FREQ_DOWN);
    check_text(readings_get(READING_GEN_FREQ), "70.17500MHz", "FREQ down twice from 70 cm");
    check_row(3, "4M", "band 4 m");
    for (int i = 0; i < 20; i++)
        PRESS(KEY_FREQ_DOWN);
    check_text(readings_get(READING_GEN_FREQ), "1.90500MHz", "FREQ down to the first band");
    check_row(3, "160M", "band 160 m");
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_MHZ);
    check_row(3, "20M", "band of a typed frequency");
    PRESS(KEY_FREQ_DOWN);
    check_text(readings_get(READING_GEN_FREQ), "14.17500MHz", "FREQ down inside the band: to its middle");
    PRESS(KEY_1, KEY_4, KEY_POINT, KEY_5);
    check_value(row_has(3, "20M"), 0, "band hidden while a frequency is typed");
    PRESS(KEY_MHZ);
    check_value(row_has(3, "M"), 0, "no band outside the bands");

    /* S steps at 14.5 MHz: S9 is -73 dBm. From -100 dBm up to S5, S9, S9+10 dB. */
    check_value(row_has(5, "S"), 0, "no S units before an S step");
    PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-97.0dBm", "LEVEL up from -100 dBm");
    check_row(5, "|           S5", "S units below the level");
    PRESS(KEY_LEVEL_UP, KEY_LEVEL_UP, KEY_LEVEL_UP, KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-73.0dBm", "S9 below 30 MHz");
    check_row(5, "S9", "S9 shown");
    PRESS(KEY_LEVEL_UP);
    check_row(5, "S9+10dB", "S9+10 dB shown");
    for (int i = 0; i < 10; i++)
        PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-23.0dBm", "S9+50 dB: S9+60 dB is above the N socket's -20 dBm");
    PRESS(KEY_LEVEL);
    app_knob(-1);
    poll_all();
    check_row(5, "S9+49.9dB", "S units follow the knob");
    PRESS(KEY_SELECT, KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-23.0dBm", "LEVEL up from between two steps: the next step");
    PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-13.0dBm", "S9+60 dB at the BNC socket");
    PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-13.0dBm", "nothing above S9+60 dB");
    PRESS(KEY_SELECT);

    /* 30 dB external attenuator at the N socket: the level ends at -50 dBm, so at S9+20 dB. */
    level_store_external_attenuator(0, 300);
    PRESS(KEY_LEVEL, KEY_MINUS, KEY_6, KEY_0, KEY_DBM);
    for (int i = 0; i < 6; i++)
        PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-53.0dBm", "S steps end below the level limit with an external attenuator");
    level_store_external_attenuator(0, 0);

    /* A typed level ends the S units; above 30 MHz S9 is -93 dBm. */
    PRESS(KEY_LEVEL, KEY_MINUS, KEY_1, KEY_3, KEY_5, KEY_DBM);
    check_value(row_has(5, "S"), 0, "S units gone after a typed level");
    PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-127.0dBm", "S0 below 30 MHz");
    app_knob(-1);
    poll_all();
    check_row(5, "S0-0.1dB", "below S0");
    PRESS(KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_MHZ, KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-123.0dBm", "S4 above 30 MHz");
    for (int i = 0; i < 5; i++)
        PRESS(KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-93.0dBm", "S9 above 30 MHz");
    PRESS(KEY_LEVEL_DOWN);
    check_row(5, "S8", "S8 above 30 MHz");

    /* An increment takes the keys back. */
    PRESS(KEY_LEVEL, KEY_DELTA_INCR, KEY_1, KEY_DB, KEY_LEVEL_UP);
    check_text(readings_get(READING_GEN_LEVEL), "-98.0dBm", "LEVEL up with a 1 dB increment");
    PRESS(KEY_FREQ, KEY_DELTA_INCR, KEY_1, KEY_KHZ, KEY_FREQ_UP);
    check_text(readings_get(READING_GEN_FREQ), "145.00100MHz", "FREQ up with a 1 kHz increment");

    /* Transmitter test: the receiver goes to the middle of the band, as a typed frequency. */
    app_init();
    PRESS(KEY_TX, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_MHZ);
    poll_all();
    PRESS(KEY_FREQ_UP);
    poll_all();
    check_row(2, "18.11800MHz", "TX FREQ up from 14.2 MHz");
    check_row(3, "17M", "band below the TX frequency");
    PRESS(KEY_FREQ_DOWN, KEY_FREQ_DOWN);
    poll_all();
    check_row(2, "10.12500MHz", "TX FREQ down twice");
    PRESS(KEY_RX);
    app_init();
    poll_all();
}

/* A receiver under test at AF INPUT, tuned to the generator: polls until the search ends or the
 * time runs out (one poll is 0.4 ms of emulated time). */
static receiver_model receiver = {-118.0, 1.0, 1.0};

static void poll_receiver(int polls)
{
    for (int i = 0; i < polls; i++) {
        instrument_settings now;
        bool modulated = (m.io[REG_LEVEL_DAC_LOW - IO_BASE] & 0x0Fu) != 7u;

        app_get_settings(&now);
        machine_set_receiver(&m, &receiver, now.level_tenths / 10.0, now.af_freq / 10.0, modulated);
        poll_all();
    }
}

static int search_until_done(void)
{
    int polls = 0;

    while (polls < 250000 && (sens_phase_now() == SENS_CHECKING || sens_phase_now() == SENS_SEARCHING)) {
        poll_receiver(100);
        polls += 100;
    }
    return polls;
}

static int gen_level_tenths(void)
{
    instrument_settings now;

    app_get_settings(&now);
    return now.level_tenths;
}

static void check_found_near(double expected_dbm, double tolerance, const char *what)
{
    double found = gen_level_tenths() / 10.0;

    if (sens_phase_now() != SENS_FOUND || found < expected_dbm - tolerance || found > expected_dbm + tolerance) {
        printf("FAIL: %s: phase %d at %.1f dBm, expected about %.1f dBm\n", what, sens_phase_now(), found,
               expected_dbm);
        failures++;
    }
}

/* Whether the box of the sensitivity search shows the text in one of its rows. */
static bool box_has(const char *text)
{
    for (int row = 18; row <= 30; row++)
        if (row_has(row, text))
            return true;
    return false;
}

/* RF GEN first, so that SINAD S/N marks the reading the meter shows. */
#define SEARCH(...) PRESS(KEY_RF_GEN, KEY_SINAD_SN, __VA_ARGS__, KEY_DB)

/* SINAD S/N marks the reading; a target ended with dB searches for the generator level. */
static void test_sensitivity_search(void)
{
    app_init();
    poll_all();
    if (meter_mode() != MEASURE_SINAD)
        app_command_key(KEY_SINAD_SN); /* this EEPROM's default is S/N */
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_MHZ);

    /* Marking from the front panel; GPIB switches as the original does. */
    PRESS(KEY_SINAD_SN);
    check_row(13, "sinad:", "first press marks SINAD");
    PRESS(KEY_SINAD_SN);
    check_row(13, "s/n:", "second press switches to S/N, still marked");
    PRESS(KEY_SINAD_SN, KEY_RF_GEN);
    check_row(13, "SINAD:", "RF GEN takes the mark away");
    app_command_key(KEY_SINAD_SN);
    check_row(13, "S/N:", "the key by GPIB switches at once");
    app_command_key(KEY_SINAD_SN);

    /* The target is typed over the reading; above 40 dB it stays there. */
    PRESS(KEY_SINAD_SN, KEY_4, KEY_5, KEY_DB);
    check_row(13, "45", "a target above 40 dB stays typed");
    check_value(sens_phase_now(), SENS_OFF, "no search for 45 dB");
    PRESS(KEY_DELETE, KEY_DELETE, KEY_1, KEY_2);
    check_row(13, "sinad: 12", "target typed over the reading");
    PRESS(KEY_DB);
    check_text(readings_get(READING_GEN_LEVEL), "-73.0dBm", "the search starts at S9 below 30 MHz");
    check_row(20, "12.0dB SINAD", "title of the box");
    check_row(22, "CHECKING S9", "checking at S9");

    /* The receiver's volume too low, then right: the search starts by itself. */
    receiver.af_volts = 0.4;
    poll_receiver(3000);
    check_row(22, "INCR AF LEVEL", "volume too low");
    receiver.af_volts = 1.0;
    poll_receiver(3000);
    check_row(22, "SEARCHING", "searching once the audio is right");
    search_until_done();
    check_found_near(-118.0, 1.0, "12 dB SINAD of a receiver with 1 dB per dB");
    check_row(22, "FOUND AT", "result in the box");
    {
        char dbm[16];

        snprintf(dbm, sizeof dbm, "%s", readings_get(READING_GEN_LEVEL));
        check_row(24, dbm, "result in dBm first, as GEN LEVEL was typed");
    }
    check_row(26, "uV ", "result also as a voltage");

    /* Any key closes the box. */
    PRESS(KEY_RF_GEN);
    check_value(sens_phase_now(), SENS_OFF, "a key ends the search");
    check_value(box_has("FOUND"), 0, "a key closes the box");

    /* FM just above its threshold: 3 dB of SINAD per dB. */
    receiver.sens_dbm = -121.0;
    receiver.slope = 3.0;
    SEARCH(KEY_1, KEY_2);
    search_until_done();
    check_found_near(-121.0, 0.7, "12 dB SINAD of a steep receiver");

    /* S/N: the modulation goes off for the noise. 20 dB S/N is 8.3 dB above 12 dB SINAD here. */
    receiver.sens_dbm = -118.0;
    receiver.slope = 1.0;
    SEARCH(KEY_SINAD_SN, KEY_2, KEY_0);
    check_row(20, "20.0dB S/N", "title of an S/N search");
    search_until_done();
    check_found_near(-109.7, 1.0, "20 dB S/N");
    app_command_key(KEY_SINAD_SN); /* back to SINAD */

    /* A level typed as a voltage: the result first as a voltage. */
    PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_1, KEY_HZ);
    SEARCH(KEY_1, KEY_2);
    search_until_done();
    check_found_near(-118.0, 1.0, "12 dB SINAD with the level in uV");
    check_row(24, "uV ", "result as a voltage first, as GEN LEVEL was typed");
    check_row(26, "dBm", "result also in dBm");
    PRESS(KEY_RF_GEN, KEY_LEVEL, KEY_MINUS, KEY_1, KEY_0, KEY_0, KEY_DBM);

    /* Stopped partway: the level stays where the search left it. */
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    int partway = gen_level_tenths();
    app_knob(1);
    check_value(sens_phase_now(), SENS_OFF, "the knob ends the search");
    check_value(gen_level_tenths(), partway, "the level stays where the search stopped");

    /* A receiver more sensitive than the generator goes: the level limit. */
    receiver.sens_dbm = -150.0;
    SEARCH(KEY_1, KEY_2);
    search_until_done();
    check_value(sens_phase_now(), SENS_LIMIT, "target below the lowest level");
    check_row(24, "LEVEL LIMIT", "level limit in the box");
    check_value(gen_level_tenths(), -1400, "at the lowest level of the N socket");

    /* A deaf receiver, a wrong tone, the modulation off. */
    receiver.sens_dbm = -60.0;
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    check_row(22, "S9 SINAD LOW", "SINAD at S9 too low");
    receiver.sens_dbm = -118.0;
    PRESS(KEY_SET_MOD, KEY_FREQ, KEY_1, KEY_POINT, KEY_3, KEY_KHZ);
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    check_row(22, "FREQ NOT 1kHz", "tone not at 1 kHz");
    receiver.sens_dbm = -60.0;
    receiver.af_volts = 0.4;
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    check_row(22, "INCR AF LEVEL", "three problems: the volume");
    check_row(24, "FREQ NOT 1kHz", "three problems: the tone");
    check_row(26, "S9 SINAD LOW", "three problems: the SINAD");
    receiver.sens_dbm = -118.0;
    receiver.af_volts = 1.0;
    PRESS(KEY_SET_MOD, KEY_FREQ, KEY_1, KEY_KHZ);
    PRESS(KEY_MOD_ON_OFF);
    SEARCH(KEY_1, KEY_2);
    poll_receiver(3000);
    check_value(box_has("MOD IS OFF"), 1, "modulation off");
    PRESS(KEY_MOD_ON_OFF);

    /* Above 30 MHz S9 is -93 dBm; in the scope view the search shows the bar charts. */
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_5, KEY_MHZ, KEY_SCOPE);
    SEARCH(KEY_1, KEY_2);
    check_text(readings_get(READING_GEN_LEVEL), "-93.0dBm", "S9 above 30 MHz");
    check_row(17, "AF VOLTS", "bar charts back for the search");
    PRESS(KEY_RF_GEN);
    app_init();
    poll_all();
}

/* HELP held while switching on skips RECALL 00; another key does not. */
static void test_power_on_help(void)
{
    char defaults[24], entered[24];

    m.eeprom[0x6BB] = 0;
    m.eeprom[0x693] = 0;
    app_power_on();
    poll_all();
    snprintf(defaults, sizeof defaults, "%s", readings_get(READING_GEN_FREQ));
    m.eeprom[0x693] = 1;
    PRESS(KEY_RF_GEN, KEY_FREQ, KEY_1, KEY_4, KEY_POINT, KEY_2, KEY_5, KEY_MHZ);
    poll_all();
    snprintf(entered, sizeof entered, "%s", readings_get(READING_GEN_FREQ));

    m.key_row = 0; /* TX held */
    m.key_col = 0;
    m.key_irq = true;
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_FREQ), entered, "RF frequency with TX held at power-on");
    check_value(m.key_irq, 0, "key latch after power-on with TX held");

    m.key_row = 2; /* HELP held */
    m.key_col = 0;
    m.key_irq = true;
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_FREQ), defaults, "RF frequency with HELP held at power-on");
    check_value(m.key_irq, 0, "key latch after power-on with HELP held");
    m.key_row = m.key_col = -1;

    m.eeprom[0x693] = 0;
    app_init();
    poll_all();
}

/* RECALL at power-on from a damaged NOVRAM: the instrument still starts, and whatever is damaged
 * keeps its start value. */
static void test_damaged_last_session(void)
{
    uint8_t *novram = &m.io[0xEC00 - IO_BASE];
    char freq[24], deviation[24], increment[24] = "";
    instrument_settings s = {0};

    m.eeprom[0x6BB] = 0;
    m.eeprom[0x693] = 0;
    app_power_on();
    poll_all();
    snprintf(freq, sizeof freq, "%s", readings_get(READING_GEN_FREQ));
    snprintf(deviation, sizeof deviation, "%s", readings_get(READING_MOD_SET_LEVEL));

    m.eeprom[0x693] = 1;
    memset(novram, 0xFF, SETTINGS_IMAGE_SIZE);
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_FREQ), freq, "RF frequency after power-on from an erased NOVRAM");
    memset(novram, 0x00, SETTINGS_IMAGE_SIZE);
    app_power_on();
    poll_all();
    check_value(app_is_transmit(), 0, "transmit mode after power-on from an empty NOVRAM");
    check_text(readings_get(READING_GEN_FREQ), freq, "RF frequency after power-on from an empty NOVRAM");

    /* A good image with damaged values in it. */
    s.rf_hz = 145500000u;
    s.level_unit = LEVEL_UNIT_DBM;
    s.level_tenths = -730;
    s.mod_kind = 2u;
    s.af_level = 1000;
    s.deviation = 3000000u; /* 300 kHz */
    s.rf_level_inc = -5;
    s.sat_on = 1u;
    s.af_freq = 0; /* the frequency of the sub-audible tone */
    s.sat_level = 2000;
    settings_to_image(&s, novram);
    app_power_on();
    poll_all();
    check_text(readings_get(READING_GEN_FREQ), "145.50000MHz", "RF frequency recalled next to damaged values");
    check_text(readings_get(READING_GEN_LEVEL), "-73.0dBm", "RF level recalled next to damaged values");
    check_text(readings_get(READING_MOD_SET_LEVEL), deviation, "damaged deviation not recalled");
    app_format_increment(READING_RF_LEVEL_INC, increment);
    check_text(increment, "", "damaged level increment not recalled");
    check_value(app_sat_on(), 0, "sub-audible tone with a damaged frequency");

    m.eeprom[0x693] = 0;
    app_init();
    poll_all();
}

/* The AF generator starts at 10 mV as it leaves the attenuator accessory. */
static void test_af_default(void)
{
    tx_store_af_attenuator(0);
    app_init();
    check_value(tx_duplex_af_level(), 100, "default AF level without attenuator");

    tx_store_af_attenuator(300);
    app_init();
    check_value(tx_duplex_af_level(), 3162, "default generator level behind 30 dB");
    PRESS(KEY_TX);
    poll_all();
    check_text(readings_get(READING_AF_GEN_LEVEL), "10.0mV", "default AF level shown behind 30 dB");

    /* A damaged stored AF level gives the same 10 mV, in TX and in DUPLEX. */
    instrument_settings s;
    uint8_t image[SETTINGS_IMAGE_SIZE];

    app_get_settings(&s);
    s.af_level = 300000; /* 30 V: beyond the generator */
    settings_to_image(&s, image);
    settings_from_image(image, &s);
    check_value(s.af_level, SETTINGS_AF_LEVEL_DAMAGED, "AF level beyond the generator is damaged");
    tx_set_settings(&s);
    check_value(tx_duplex_af_level(), 3162, "damaged AF level recalled behind 30 dB");
    tx_duplex_set_af_level_value(1000);
    tx_duplex_set_af_level_value(SETTINGS_AF_LEVEL_DAMAGED);
    check_value(tx_duplex_af_level(), 3162, "damaged AF level recalled in DUPLEX behind 30 dB");

    tx_store_af_attenuator(0);
    PRESS(KEY_RX);
    poll_all();
}

/* One line the instrument sends when addressed to talk, without its line end. */
static void gpib_read_line(char *out, size_t size)
{
    m.gpib_out_len = 0;
    m.gpib_line_done = false;
    m.gpib_addr_status = 0x02;
    m.gpib_isr2 |= 0x01;
    m.gpib_do_at = m.cpu.cycles + 100;
    for (int i = 0; i < 60000 && !m.gpib_line_done; i++)
        poll_all();
    m.gpib_addr_status = 0;
    m.gpib_isr2 |= 0x01;
    m.gpib_do_at = 0;
    for (int i = 0; i < 20; i++)
        poll_all();
    size_t len = m.gpib_out_len < size - 1 ? m.gpib_out_len : size - 1;
    memcpy(out, m.gpib_out, len);
    out[len] = 0;
    out[strcspn(out, "\r\n")] = 0;
}

/* Sends a line to the instrument and waits until it has taken and run it. */
static void gpib_send_line(const char *text)
{
    machine_gpib_send(&m, text);
    for (int i = 0; i < 100000 && m.gpib_in_pos < m.gpib_in_len; i++)
        poll_all();
    for (int i = 0; i < 200; i++)
        poll_all();
}

/* ER tells a controller which way a rejected RF level was out of range, typed in volts too. */
static void test_level_entry_errors(void)
{
    static const struct {
        const char *command;
        uint8_t error;
    } cases[] = {
        {"RGLV1000VL", ENTRY_ERROR_LEVEL_HIGH}, /* beyond any voltage the firmware takes */
        {"RGLV-50DM", ENTRY_ERROR_LEVEL_HIGH},  /* taken: ER keeps the last error */
        {"RGLV100VL", ENTRY_ERROR_LEVEL_HIGH},
        {"RGLV-200DM", ENTRY_ERROR_LEVEL_LOW},
        {"RGLV200DM", ENTRY_ERROR_LEVEL_HIGH},
        {"RGLV0.001UV", ENTRY_ERROR_LEVEL_LOW},
    };
    char line[32], expected[8];

    app_init();
    poll_all();
    machine_gpib_set_remote(&m, true);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        gpib_send_line(cases[i].command);
        gpib_send_line("ER");
        gpib_read_line(line, sizeof line);
        snprintf(expected, sizeof expected, "%u", cases[i].error);
        check_text(line, expected, cases[i].command);
    }
    check_text(readings_get(READING_GEN_LEVEL), "-50.0dBm", "RF level after the rejected entries");
    machine_gpib_set_remote(&m, false);
    app_init();
    poll_all();
}

/* Text from the host to the serial port; then the instrument runs long enough to answer. */
static void serial_send(const char *text, int polls)
{
    if (serial.in_pos == serial.in_len)
        serial.in_pos = serial.in_len = 0;
    memcpy(serial.in + serial.in_len, text, strlen(text));
    serial.in_len += strlen(text);
    for (int i = 0; i < polls; i++)
        poll_all();
}

/* What the instrument has sent to the host since the last call. */
static const char *serial_take(void)
{
    static char copy[SERIAL_SIZE];

    memcpy(copy, serial.out, serial.out_len + 1);
    serial.out_len = 0;
    serial.out[0] = 0;
    return copy;
}

static void check_serial(const char *text, const char *expected, const char *what)
{
    serial_send(text, 50);
    check_text(serial_take(), expected, what);
}

/* The serial port acts as an AR488 adapter with the instrument on its bus. */
static void test_serial(void)
{
    char line[64], expected[80];

    app_init();
    poll_all();
    /* For comparison, before the serial port is open: then the GPIB board is ignored. */
    gpib_send_line("RD28");
    gpib_read_line(line, sizeof line);
    serial.connected = 1;
    serial_send("", 2);
    check_serial("++ver\r", "Marconi 2955 serial GPIB, AR488 compatible, ver. 1\r\n", "++ver");
    check_serial("++addr\r", "1\r\n", "default address, as an AR488");
    check_serial("++read_tmo_ms\r\n", "1200\r\n", "default time-out, CR LF ends one line");
    check_serial("++foo\r", "Unrecognized command\r\n", "unknown command");
    check_serial("++auto 7\r", "Invalid parameter\r\n", "auto out of range");
    check_serial("++addr 31\r", "Invalid parameter\r\n", "address out of range");
    check_serial("++addr 0\r++addr\r", "0\r\n", "address 0: the adapter has none of its own");
    check_serial("++spoll 0\r", "", "spoll at address 0");
    check_serial("++addr 1\r", "", "address 1 again");
    check_serial("++mode\r", "1\r\n", "controller mode");
    check_serial("++savecfg\r", "EEPROM not supported.\r\n", "savecfg");

    /* Nobody at address 1: the line is lost and a read ends without an answer. */
    check_serial("RD27\r++read eoi\r", "", "no instrument at address 1");
    check_value(gpib_variable_enabled(), 1, "still local");

    /* As private scripts set up the adapter: the instrument at its address 6. */
    check_serial("++auto 0\r++addr 6\r++eot_enable 0\r", "", "set-up");
    check_serial("++addr\r", "6\r\n", "address 6");
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    check_serial("RD27\r", "", "no answer without a read");
    check_value(gpib_variable_enabled(), 0, "remote after the first line");
    check_serial("++read eoi\r", expected, "RD27 read with EOI");
    check_serial("++read eoi\r", "", "nothing more to read");
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    check_serial("RD27\r++read 10\r", expected, "read up to LF");
    snprintf(expected, sizeof expected, "%s\r\n", line);
    check_serial("RD28\r++read\r", expected, "the same answer as over GPIB");

    /* A page comes one line per read, as each LF carries EOI. */
    check_serial("RD39\r++read eoi\r", "     RECEIVER TEST\r\n", "first line of RD39");
    check_serial("++read eoi\r", "     -------------\r\n", "second line of RD39");
    check_serial("PG\r", "", "PG empties the output");
    check_serial("++read eoi\r", "", "nothing after PG");

    /* ++auto 1 reads after every line; ++auto 2 only after a query ending in '?'. */
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    check_serial("++auto 1\rRD27\r", expected, "auto read");
    check_serial("RX\r", "", "auto read without an answer");
    check_serial("++auto 2\rRD27\r", "", "auto 2 reads only after a query");
    check_serial("++read\r", expected, "the answer is still there");
    check_serial("++auto 0\r", "", "auto off");

    /* EOT character after the byte with EOI. */
    snprintf(expected, sizeof expected, "%s\r\n*", readings_get(READING_GEN_FREQ));
    check_serial("++eot_enable 1\r++eot_char 42\rRD27\r++read eoi\r", expected, "EOT character");
    check_serial("++eot_enable 0\r", "", "EOT off");

    /* With ++eoi 1 only EOI ends a read, not the character asked for, as on an AR488. */
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    check_serial("++eoi 1\rRD27\r++read 46\r", expected, "++eoi 1: EOI ends the read");
    check_serial("++eoi 0\r", "", "EOI off");

    /* With ETX as the end byte, ++eor 5 reads up to it. */
    snprintf(expected, sizeof expected, "%s\r\n\003", readings_get(READING_GEN_FREQ));
    check_serial("EX\rRD27\r++read eoi\r", expected, "EX: EOI with ETX");
    check_serial("LF\r", "", "LF again");

    /* Escaped plus signs make a data line out of what looks like a command. */
    snprintf(expected, sizeof expected, "%s\r\n", readings_get(READING_GEN_FREQ));
    check_serial("\033+\033+RD27\r++read eoi\r", expected, "escaped ++ is data");

    /* Status byte: a syntax error, with and without a service request. */
    check_serial("QQ\r++spoll\r", "34\r\n", "spoll after a syntax error");
    check_serial("++spoll\r", "34\r\n", "error bits stay until a read");
    check_serial("++srq\r", "0\r\n", "no SRQ with SQ0");
    check_serial("SQ1\rQQ\r++srq\r", "1\r\n", "SRQ with SQ1");
    check_serial("++spoll 6\r", "98\r\n", "spoll of address 6 withdraws the request");
    check_serial("++srq\r", "0\r\n", "SRQ withdrawn");
    check_serial("QQ\r++spoll all\r", "SRQ:6,98\r\n\r\n", "spoll all");
    check_serial("++spoll 5\r", "", "no device at address 5");
    check_serial("PG\rSQ0\r", "", "status cleared");
    check_serial("++spoll\r", "0\r\n", "status byte 0");

    /* SK: a read waits for the key, up to its time-out. */
    check_serial("SK\r++read eoi\r", "", "waiting for a key");
    app_key(KEY_CODE(0, 1));
    check_serial("", "I\r\n", "the key pressed (code 2)");
    check_serial("++read_tmo_ms 100\rSK\r++read eoi\r", "", "waiting for a key again");
    serial_send("", 400); /* 160 ms */
    check_serial("++ver\r", "Marconi 2955 serial GPIB, AR488 compatible, ver. 1\r\n", "the read has timed out");
    app_key(KEY_CODE(0, 1)); /* the SK still waits */
    check_serial("PG\r", "", "drop the key");
    check_serial("++read_tmo_ms 1200\r", "", "time-out back");

    /* Remote state: GTL, LLO and REN. */
    check_serial("++loc\r", "", "loc");
    check_value(gpib_variable_enabled(), 1, "local after ++loc");
    check_serial("++llo\r", "", "llo");
    check_value(gpib_variable_enabled(), 0, "remote after ++llo");
    app_key(KEY_HELP);
    poll_all();
    check_value(gpib_variable_enabled(), 0, "HELP does nothing under local lockout");
    check_serial("++ren 0\r", "", "REN off");
    check_value(gpib_variable_enabled(), 1, "local without REN");
    check_serial("RD27\r", "", "a line without REN");
    check_value(gpib_variable_enabled(), 1, "still local without REN");
    check_serial("++ren 1\r++read eoi\r", expected, "the line got through");
    check_serial("RD27\r++read eoi\r", expected, "remote again");
    app_key(KEY_HELP);
    poll_all();
    check_value(gpib_variable_enabled(), 1, "HELP returns to local");

    /* Debug messages: the DG command. */
    check_serial("DG1\r", "", "DG1");
    check_value(debug_output_on, 1, "debug on");

    /* One controller at a time: while the serial port is open, the GPIB board is ignored.
     * Each port keeps its own SK. */
    check_serial("++loc\r", "", "local before GPIB");
    machine_gpib_set_remote(&m, true);
    machine_gpib_send(&m, "DG0SK");
    serial_send("", 200);
    check_value(debug_output_on, 1, "a GPIB line waits while the serial port is open");
    check_value(gpib_variable_enabled(), 1, "remote on GPIB does not count while the serial port is open");
    serial.connected = 0;
    serial_send("", 200);
    check_value(debug_output_on, 0, "the GPIB line runs once the serial port is closed");
    check_value(gpib_variable_enabled(), 0, "remote on GPIB counts again");
    serial.connected = 1;
    check_serial("++addr 6\rSK\r++read eoi\r", "", "SK over the serial port");
    app_key(KEY_CODE(0, 1));
    check_serial("", "I\r\n", "the key goes to the serial port");
    serial.connected = 0;
    poll_all();
    app_key(KEY_CODE(0, 1));
    poll_all();
    gpib_read_line(line, sizeof line);
    check_text(line, "I", "the SK from GPIB still has its key");
    machine_gpib_set_remote(&m, false);
    poll_all();
    serial.connected = 1;
    check_serial("++addr 6\r", "", "address 6 again");

    /* Device clear empties the output. */
    check_serial("RD27\r++clr\r++read eoi\r", "", "nothing after ++clr");

    /* The host takes a few bytes at a time. */
    serial.room = 3;
    serial_send("++ver\r", 100);
    check_text(serial_take(), "Marconi 2955 serial GPIB, AR488 compatible, ver. 1\r\n", "slow host");
    serial.room = 0;

    /* Closing the port ends the remote state; the adapter starts again with its defaults. */
    check_serial("RD27\r", "", "remote");
    check_value(gpib_variable_enabled(), 0, "remote before closing");
    serial.connected = 0;
    poll_all();
    check_value(gpib_variable_enabled(), 1, "local after closing the port");
    serial.connected = 1;
    check_serial("++addr 9\r++default\r++addr\r", "1\r\n", "++default: address 1");
    check_serial("++auto 1\r", "", "auto on before closing");
    serial.connected = 0;
    poll_all();
    serial.connected = 1;
    check_serial("++auto\r", "0\r\n", "defaults after opening the port");

    /* What a closed session left unread does not run in the next one. */
    check_serial("++addr 6\rSK\r++read\rRD27\r++addr 9\r", "", "a read waits for a key");
    serial.connected = 0;
    poll_all();
    serial.connected = 1;
    check_serial("++addr\r", "1\r\n", "the rest of the last session is dropped");
    check_value(gpib_variable_enabled(), 1, "SK of the last session gone");

    /* Verbose: echo and prompt, a new line before the answer to a ++ command as on an AR488. */
    check_serial("++verbose\r", "Verbose: ON\r\n> ", "verbose on");
    check_serial("++ver\r", "++ver\r\r\nMarconi 2955 serial GPIB, AR488 compatible, ver. 1\r\n> ", "verbose ++ver");
    check_serial("++verbose\r", "++verbose\r\r\nVerbose: OFF\r\n", "verbose off");

    serial.connected = 0;
    poll_all();
    app_init();
    poll_all();
}

/* Both keypad parsers take the same entries; parse_entry refuses what does not fit 32 bits. */
static void test_parse_entry(void)
{
    static const char *bad[] = {"", "-", ".", "1-", "1.2.3", "+1", "1e3"};
    int32_t whole;
    double number;

    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        uint8_t len = (uint8_t)strlen(bad[i]);

        check_value(parse_entry(bad[i], len, 10, &whole), 0, bad[i]);
        check_value(parse_entry_number(bad[i], len, &number), 0, bad[i]);
    }
    check_value(parse_entry("-12.5", 5, 100, &whole) && whole == -1250, 1, "-12.5 at 0.01");
    check_value(parse_entry_number("-12.5", 5, &number) && number == -12.5, 1, "-12.5 as a number");
    check_value(parse_entry("2147483647", 10, 1, &whole) && whole == 2147483647, 1, "largest entry");
    check_value(parse_entry("2147483648", 10, 1, &whole), 0, "entry beyond 32 bits");
    check_value(parse_entry_number("2147483648", 10, &number) && number == 2147483648.0, 1,
                "number beyond 32 bits");
}

/* Before a firmware update, in TX where the AF generator runs: the most attenuation with the
 * socket and power range bits left alone, the fourth 10 dB pad in, no modulation and no audio,
 * and the notice on the screen. */
static void test_firmware_update(void)
{
    PRESS(KEY_TX);
    poll_all();
    uint8_t switching = m.io[REG_ATTEN - IO_BASE] & 0x1Fu;

    app_firmware_update();
    check_value(m.io[REG_ATTEN - IO_BASE], 0xE0 | switching, "attenuators for a firmware update");
    check_value(m.io[REG_SYNTH_DATA - IO_BASE] & 0x80, 0, "fourth pad for a firmware update");
    check_value(m.io[REG_LEVEL_DAC_LOW - IO_BASE] & 0x0F, 7, "modulation output for a firmware update");
    check_value(m.io[REG_AF_LEVEL - IO_BASE], 0, "AF oscillator level for a firmware update");
    check_value(m.io[REG_MOD_LEVEL - IO_BASE], 0, "1 kHz source level for a firmware update");
    check_value(m.io[REG_AF_RANGE_DAC - IO_BASE], 0, "AF generator output for a firmware update");
    check_value(m.leds & 0xE0, 0, "modulation LEDs for a firmware update");
    check_row(2, "firmware update", "title for a firmware update");
    check_row(5, "THE PROCESSOR WAITS IN ITS USB BOOT", "notice for a firmware update");
    check_row(13, "OR UNPLUG USB AND SWITCH OFF AND ON.", "last line for a firmware update");

    app_init();
    poll_all();
}

/* HOLD DISPLAY held while switching on asks for the boot loader, with the generator parked
 * and the notice shown. Another key, or none, does not. */
static void test_power_on_boot_loader(void)
{
    m.key_row = m.key_col = -1;
    app_power_on();
    poll_all();
    m.key_row = 2; /* HELP held */
    m.key_col = 0;
    m.key_irq = true;
    app_power_on();
    poll_all();
    check_value(boot_loader_calls, 0, "boot loader without HOLD DISPLAY held at power-on");

    m.key_row = 5; /* HOLD DISPLAY held */
    m.key_col = 0;
    m.key_irq = true;
    app_power_on();
    check_value(boot_loader_calls, 1, "boot loader with HOLD DISPLAY held at power-on");
    check_value(boot_loader_atten & 0xE0, 0xE0, "attenuators when the boot loader starts");
    check_value(boot_loader_notice, 1, "notice when the boot loader starts");

    m.key_row = m.key_col = -1;
    keys_rearm();
    app_init();
    poll_all();
}

static void read_screen_lines(FILE *f, char lines[][LINE_SIZE], int count)
{
    for (int i = 0; i < count; i++) {
        if (!fgets(lines[i], LINE_SIZE, f))
            lines[i][0] = 0;
        lines[i][strcspn(lines[i], "\r\n")] = 0;
    }
}

/* Our firmware shows the amateur band below the frequency (row 3 from column 11), where the
 * original leaves the row empty. That addition is not counted as a difference. */
#define BAND_ROW 3
#define BAND_FROM (3u + 11u) /* "NN|" comes before the columns */
#define BAND_WIDTH 4u

static void hide_band_name(char *ours, const char *theirs)
{
    size_t ours_len = strlen(ours), theirs_len = strlen(theirs);
    bool name = false;

    for (size_t i = BAND_FROM; i < BAND_FROM + BAND_WIDTH && i < ours_len; i++) {
        if (!strchr("0123456789MC ", ours[i]) || (i < theirs_len && theirs[i] != ' '))
            return;
        name |= ours[i] != ' ';
    }
    if (!name)
        return;
    for (size_t i = BAND_FROM; i < BAND_FROM + BAND_WIDTH && i < ours_len; i++)
        ours[i] = ' ';
    while (ours_len > 3u && ours[ours_len - 1] == ' ')
        ours[--ours_len] = 0;
}

static void compare_screen(FILE *reference, int checkpoint)
{
    static const int rows[] = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    char ours[SCREEN_ROWS][LINE_SIZE], theirs[SCREEN_ROWS][LINE_SIZE];

    FILE *tmp = tmpfile();
    machine_print_screen(&m, tmp);
    rewind(tmp);
    read_screen_lines(tmp, ours, SCREEN_ROWS);
    fclose(tmp);
    read_screen_lines(reference, theirs, SCREEN_ROWS);

    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        const char *a = ours[rows[i]], *b = theirs[rows[i]];
        if (rows[i] == BAND_ROW)
            hide_band_name(ours[rows[i]], b);
        if (strcmp(a, b)) {
            printf("FAIL: checkpoint %d row %d\n  reference: %s\n  firmware:  %s\n", checkpoint, rows[i], b, a);
            failures++;
        }
    }
}

static void skip_lines(FILE *f, int count)
{
    char line[LINE_SIZE * 4];
    while (count-- && fgets(line, sizeof line, f))
        ;
}

static void replay(const char *scenario, const char *reference)
{
    char line[128];
    int checkpoints = 0;

    FILE *script = fopen(scenario, "r");
    FILE *golden = fopen(reference, "r");

    if (!script || !golden) {
        puts("FAIL: cannot open scenario or reference");
        failures++;
        return;
    }
    while (fgets(line, sizeof line, script)) {
        int a, b;
        unsigned long long hz;
        if (sscanf(line, "key %d %d", &a, &b) == 2) {
            app_key(KEY_CODE(a, b));
        } else if (sscanf(line, "knob %d", &a) == 1) {
            app_knob((int8_t)a);
        } else if (sscanf(line, "rf %llu", &hz) == 1) {
            machine_set_rf(&m, hz, true);
        } else if (sscanf(line, "adc %d %d", &a, &b) == 2) {
            m.adc[a] = (uint8_t)b;
        } else if (sscanf(line, "run %llu", &hz) == 1) {
            for (unsigned long long i = 0; i < hz / 20000u; i++)
                poll_all();
        } else if (!strncmp(line, "settings", 8))
            skip_lines(golden, 4);
        else if (!strncmp(line, "screen", 6))
            compare_screen(golden, ++checkpoints);
    }
    fclose(script);
    fclose(golden);
    printf("%d checkpoints compared\n", checkpoints);
}

int main(int argc, char **argv)
{
    machine_init(&m);
    if (argc == 5 && !strcmp(argv[1], "level")) {
        if (!machine_load(argv[4], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        level_set((int16_t)atoi(argv[2]), (uint8_t)atoi(argv[3]));
        printf("E017=%02X E01A=%02X E01B=%02X E001=%02X\n", m.io[REG_ATTEN - IO_BASE],
               m.io[REG_LEVEL_DAC_LOW - IO_BASE], m.io[REG_LEVEL_DAC_HIGH - IO_BASE],
               m.io[REG_SYNTH_DATA - IO_BASE]);
        return 0;
    }
    if (argc == 6 && !strcmp(argv[1], "meter")) {
        /* Applies a voltmeter input, runs the measurement and prints the reading rows. */
        char rows[SCREEN_ROWS][LINE_SIZE];
        if (!machine_load(argv[4], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        m.af_model = true;
        m.af_volts = atof(argv[2]);
        m.af_notch_volts = atof(argv[3]);
        m.status_in = 0x04;
        app_init();
        if (atoi(argv[5]))
            app_key(KEY_MOD_ON_OFF);
        for (int i = 0; i < 2000; i++)
            app_poll();
        FILE *tmp = tmpfile();
        machine_print_screen(&m, tmp);
        rewind(tmp);
        read_screen_lines(tmp, rows, SCREEN_ROWS);
        fclose(tmp);
        uint8_t values[4];
        meter_debug(values);
        printf("%s\n%s\nDBG %02X %02X %02X %02X\n", rows[11], rows[13], values[0], values[1], values[2], values[3]);
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "afreq")) {
        /* Feeds a period count, varied by one so that each sample differs, and prints the reading. */
        int status = atoi(argv[2]), period = atoi(argv[3]);
        char rows[SCREEN_ROWS][LINE_SIZE];
        if (!machine_load(argv[4], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        m.status_in = (uint8_t)(0x04 | status);
        app_init();
        for (int i = 0; i < 20000; i++) {
            m.timer_hold[3] = (uint16_t)(period + (i / 11) % 2);
            app_poll();
        }
        FILE *tmp = tmpfile();
        machine_print_screen(&m, tmp);
        rewind(tmp);
        read_screen_lines(tmp, rows, SCREEN_ROWS);
        fclose(tmp);
        printf("%s\n", rows[11]);
        return 0;
    }
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "script")) {
        /* Runs an emulator script from stdin against the firmware, with the same output.
         * An optional file gives the settings the NOVRAM holds at power-on. */
        char line[128];
        if (!machine_load(argv[2], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        if (argc == 4 && !machine_load_settings(&m, argv[3])) {
            puts("cannot load settings");
            return 1;
        }
        m.status_in = 0x04;
        app_power_on();
        while (fgets(line, sizeof line, stdin)) {
            int a, b;
            unsigned long long n;
            unsigned addr;
            if (sscanf(line, "key %d %d", &a, &b) == 2) {
                app_key(KEY_CODE(a, b));
            } else if (!strncmp(line, "gpibread", 8)) {
                int empty = 0;
                while (empty < 2) {
                    m.gpib_out_len = 0;
                    m.gpib_line_done = false;
                    m.gpib_addr_status = 0x02;
                    m.gpib_isr2 |= 0x01;
                    m.gpib_do_at = m.cpu.cycles + 100;
                    for (int i = 0; i < 60000 && !m.gpib_line_done; i++)
                        poll_all();
                    m.gpib_addr_status = 0;
                    m.gpib_isr2 |= 0x01;
                    m.gpib_do_at = 0;
                    for (int i = 0; i < 20; i++)
                        poll_all();
                    fwrite(m.gpib_out, 1, m.gpib_out_len, stdout);
                    empty = m.gpib_out_len <= 1 ? empty + 1 : 0;
                }
            } else if (!strncmp(line, "gpib ", 5)) {
                char *text = line + 5;
                text[strcspn(text, "\r\n")] = 0;
                machine_gpib_send(&m, text);
            } else if (!strncmp(line, "vin ", 4)) {
                double volts, notch;
                if (sscanf(line, "vin %lf %lf", &volts, &notch) == 2) {
                    m.af_model = true;
                    m.af_volts = volts;
                    m.af_notch_volts = notch;
                }
            } else if (sscanf(line, "status %i", &a) == 1) {
                m.status_in = (uint8_t)a;
            } else if (sscanf(line, "remote %d", &a) == 1) {
                machine_gpib_set_remote(&m, a != 0);
            } else if (sscanf(line, "lockout %d", &a) == 1) {
                machine_gpib_set_lockout(&m, a != 0);
            } else if (!strncmp(line, "spoll", 5)) {
                printf("SPOLL=%02X\n", machine_gpib_serial_poll(&m));
            } else if (sscanf(line, "knob %d", &a) == 1) {
                app_knob((int8_t)a);
            } else if (!strncmp(line, "rfin ", 5)) {
                double mw;
                if (sscanf(line, "rfin %llu %lf %d", &n, &mw, &a) == 3)
                    machine_set_rf_input(&m, n, mw, a != 0);
            } else if (!strncmp(line, "afin ", 5)) {
                double volts, hz, sinad;
                if (sscanf(line, "afin %lf %lf %lf", &volts, &hz, &sinad) == 3)
                    machine_set_af_input(&m, volts, hz, sinad);
            } else if (sscanf(line, "overheat %d", &a) == 1) {
                machine_set_overheat(&m, a != 0);
            } else if (sscanf(line, "rf %llu", &n) == 1) {
                machine_set_rf(&m, n, true);
            } else if (sscanf(line, "adc %d %d", &a, &b) == 2) {
                m.adc[a] = (uint8_t)b;
            } else if (sscanf(line, "run %llu", &n) == 1) {
                for (unsigned long long i = 0; i < n / 20000u; i++)
                    poll_all();
            } else if (sscanf(line, "peek %x", &addr) == 1) {
                printf("%04X=%02X\n", addr, hal_read((uint16_t)addr));
            } else if (!strncmp(line, "leds", 4)) {
                printf("leds=%02X\n", m.leds);
            } else if (sscanf(line, "rawscreen %d %d", &a, &b) == 2) {
                for (int row = a; row <= b; row++) {
                    printf("%2d|", row);
                    for (int col = 0; col < SCREEN_COLS; col++)
                        printf("%02X", m.screen[row][col]);
                    printf("\n");
                }
            }
        }
        return 0;
    }
    if (argc >= 5 && !strcmp(argv[1], "modes")) {
        /* Applies an input, presses keys with measurements in between, prints the second reading. */
        char rows[SCREEN_ROWS][LINE_SIZE];
        if (!machine_load(argv[4], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        m.af_model = true;
        m.af_volts = atof(argv[2]);
        m.af_notch_volts = atof(argv[3]);
        m.status_in = 0x04;
        app_init();
        for (int i = 0; i < 3000; i++)
            app_poll();
        for (int i = 5; i + 1 < argc; i += 2) {
            app_key(KEY_CODE(atoi(argv[i]), atoi(argv[i + 1])));
            for (int j = 0; j < 3000; j++)
                app_poll();
        }
        FILE *tmp = tmpfile();
        machine_print_screen(&m, tmp);
        rewind(tmp);
        read_screen_lines(tmp, rows, SCREEN_ROWS);
        fclose(tmp);
        printf("E03B=%02X E03E=%02X\n", m.io[0xE03B - IO_BASE], m.io[0xE03E - IO_BASE] & 0x04);
        for (int r = 11; r <= 19; r += 2)
            printf("%s\n", rows[r]);
        printf("E03D=%02X E03E=%02X\n", m.io[0xE03D - IO_BASE], m.io[0xE03E - IO_BASE]);
        for (int row = 13; row < SCREEN_ROWS; row++) {
            printf("%2d|", row);
            for (int col = 0; col < SCREEN_COLS; col++)
                printf("%02X", m.screen[row][col]);
            printf("\n");
        }
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "keys")) {
        /* Presses the keys given as row and column pairs and prints the AF switching state. */
        char rows[SCREEN_ROWS][LINE_SIZE];
        if (!machine_load(argv[2], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        app_init();
        for (int i = 3; i + 1 < argc; i += 2)
            app_key(KEY_CODE(atoi(argv[i]), atoi(argv[i + 1])));
        FILE *tmp = tmpfile();
        machine_print_screen(&m, tmp);
        rewind(tmp);
        read_screen_lines(tmp, rows, SCREEN_ROWS);
        fclose(tmp);
        printf("E03B=%02X E03E=%02X\n%s\n%s\n", m.io[0xE03B - IO_BASE], m.io[0xE03E - IO_BASE], rows[13], rows[15]);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "sweep")) {
        /* Reads "V VN" lines, measures each and prints the bar chart rows as character codes. */
        char input[64];
        double volts, notch;
        if (!machine_load(argv[2], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        m.af_model = true;
        m.status_in = 0x04;
        m.af_volts = 1.0;
        m.af_notch_volts = 0.1;
        app_init();
        while (fgets(input, sizeof input, stdin) && sscanf(input, "%lf %lf", &volts, &notch) == 2) {
            m.af_volts = volts;
            m.af_notch_volts = notch;
            for (int i = 0; i < 2000; i++)
                app_poll();
            for (int row = 11; row < SCREEN_ROWS; row++) {
                printf("%2d|", row);
                for (int col = 0; col < SCREEN_COLS; col++)
                    printf("%02X", m.screen[row][col]);
                printf("\n");
            }
            uint8_t values[4];
            meter_debug(values);
            }
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "regs")) {
        /* Replays a scenario with the real EEPROM and prints the final control registers. */
        static const uint16_t list[] = {0xE010, 0xE011, 0xE012, 0xE013, 0xE015, 0xE016, 0xE018, 0xE019, 0xE01A};
        char line[128];
        FILE *script = fopen(argv[2], "r");
        if (!script || !machine_load(argv[3], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot open scenario or EEPROM image");
            return 1;
        }
        app_init();
        while (fgets(line, sizeof line, script)) {
            int a, b;
            if (sscanf(line, "key %d %d", &a, &b) == 2)
                app_key(KEY_CODE(a, b));
            else if (sscanf(line, "knob %d", &a) == 1)
                app_knob((int8_t)a);
        }
        fclose(script);
        for (size_t i = 0; i < sizeof list / sizeof list[0]; i++)
            printf("%04X=%02X ", list[i], m.io[list[i] - IO_BASE]);
        printf("\n");
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "track")) {
        if (!machine_load(argv[3], m.eeprom, sizeof m.eeprom, true)) {
            puts("cannot load EEPROM image");
            return 1;
        }
        synth_set_frequency(strtol(argv[2], NULL, 10));
        printf("E016=%02X E018=%02X E019=%02X\n", m.io[REG_ROUTING - IO_BASE],
               m.io[REG_MOD_TRACKING - IO_BASE], m.io[REG_IF_CORRECTION - IO_BASE]);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "synth")) {
        log_synth = 1;
        synth_set_frequency(strtol(argv[2], NULL, 10));
        printf("\n");
        return 0;
    }
    test_keys();
    m.status_in = 0x04;
    app_init();
    if (argc == 3)
        replay(argv[1], argv[2]);
    else {
        test_mod_presets();
        test_leds();
        test_af_attenuator();
        test_power_on_recall();
        test_damaged_last_session();
        test_power_on_help();
        test_band_and_s_steps();
        test_sensitivity_search();
        test_af_default();
        test_level_entry_errors();
        test_serial();
        test_parse_entry();
        test_firmware_update();
        test_power_on_boot_loader();
    }
    puts(failures ? "firmware tests FAILED" : "firmware tests passed");
    return failures != 0;
}
