/* Marconi 2955 memory map and peripherals, as far as they are modelled so far. */
#ifndef MACHINE_H
#define MACHINE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "cpu8085.h"
#include "realtime.h"

#define MACHINE_CPU_HZ 2500000u /* T-states per second: the 8085 halves its 5 MHz clock */
#define ROM_SIZE 0xE000u
#define SCREEN_COLS 40
#define SCREEN_ROWS 32
#define IO_BASE 0xE000u
#define IO_SIZE 0x1000u
#define GPIB_BUFFER 8192u
#define RF_DIGITS 9

typedef struct machine {
    cpu8085 cpu;
    uint8_t rom[ROM_SIZE];
    uint8_t eeprom[0x800];
    uint8_t ram[0x800];
    uint8_t io[IO_SIZE];              /* last value written, FFh until then */
    uint32_t io_reads[IO_SIZE];
    uint32_t io_writes[IO_SIZE];
    uint8_t screen[SCREEN_ROWS][SCREEN_COLS];
    uint8_t screen_col, screen_row;
    uint8_t columns;                  /* keyboard column drive */
    uint8_t leds;
    int key_row, key_col;             /* -1 when no key is held */
    uint64_t key_release;
    bool key_irq;                     /* key flip-flop, drives RST 6.5 */
    uint8_t status_in;                /* static bits of the EE00 status input */
    uint64_t rom_writes, eeprom_writes;
    FILE *trace;

    /* NEC uPD7210 GPIB controller */
    uint8_t gpib_isr1, gpib_isr2, gpib_imr1, gpib_imr2, gpib_addr_status;
    uint8_t gpib_switches;
    uint8_t gpib_in[GPIB_BUFFER];
    size_t gpib_in_len, gpib_in_pos;
    uint8_t gpib_out[GPIB_BUFFER];
    size_t gpib_out_len;
    uint64_t gpib_di_at, gpib_do_at; /* 0 = nothing scheduled */
    bool gpib_line_done;             /* the talker has sent LF */
    bool gpib_remote;                /* instrument is in the GPIB remote state */
    bool gpib_lockout;               /* local lockout: HELP may not return to local */
    bool gpib_8291a;                 /* the chip is an Intel 8291A */
    bool gpib_stay_local;            /* its local message rtl is set: no remote state */

    uint8_t adc[4];                  /* ADC0809 inputs: peak, trough, RMS, horizontal shift */
    uint8_t adc_output;              /* result of the last conversion started by a write */
    bool af_model;                   /* the RMS input is derived from the voltages below */
    double af_volts, af_notch_volts; /* voltmeter input, without and with the notch filter */

    uint16_t watch_addr;             /* reads of this address are counted per program counter */
    uint32_t watch_hits[0x10000];

    /* Am9513: only reading hold registers is modelled, values come from the script */
    uint16_t timer_hold[6];          /* index 1-5 is the counter number */
    uint8_t timer_group;             /* counter selected by the data pointer */
    uint8_t timer_pointer;           /* the last data pointer command */
    bool timer_high_byte;
    uint16_t rf_gate;                /* gate length written to counter 2, 0 = not yet */

    /* RF counter: nine BCD digits, selected through AA15 and read from AA14 */
    uint64_t rf_hz;                  /* applied frequency */
    bool rf_present;                 /* a signal is applied, measurements complete */
    bool rf_gate_done;               /* Am9513 counter 2 output, status bit 2 */
    uint64_t rf_gate_at;             /* 0 = no measurement running */

    /* Signal models for the front panel, off until set through the functions below. */
    bool rf_model;                   /* power meter and RF counter follow the RF input */
    double rf_input_mw;              /* power applied to one RF socket */
    bool rf_input_bnc;               /* applied to the BNC socket, else to the N socket */
    double rf_fm_khz, rf_tone_hz;    /* its FM: peak deviation and tone; only the real-time model uses them */
    bool overheat;                   /* the N socket pad reports too hot */
    bool af_counter_model;           /* counter 3 measures the period of af_hz */
    double af_hz;                    /* frequency at AF INPUT */
    uint64_t af_capture_at;          /* when the next period reaches the hold register, 0 = none */
    bool af_follows_generator;       /* see machine_set_af_receiver */
    double af_sinad_db;
    uint32_t receiver_random;        /* random state for the scatter of the simulated receiver */

    realtime_model rt;
} machine;

void machine_init(machine *m);
bool machine_load(const char *path, uint8_t *dst, size_t size, bool exact);
bool machine_load_settings(machine *m, const char *path);
void machine_run(machine *m, uint64_t cycles);
bool machine_run_to(machine *m, uint16_t pc, uint64_t max_cycles); /* false on timeout */
void machine_press_key(machine *m, int row, int col, uint64_t hold);
void machine_knob(machine *m, int direction);
void machine_tick(machine *m);                         /* applies time-dependent events */
void machine_gpib_send(machine *m, const char *text);  /* addressed to listen, text + LF */
void machine_gpib_set_remote(machine *m, bool remote);
void machine_gpib_set_lockout(machine *m, bool lockout);
/* Take Control arrives while the instrument is addressed to talk, from a disturbed Serial Poll Disable: the chip
 * becomes the controller in charge. Until it is none any more, machine_gpib_send does not get through. */
void machine_gpib_take_control(machine *m);
/* A serial poll: returns the status byte and withdraws the service request. */
uint8_t machine_gpib_serial_poll(machine *m);
void machine_set_rf(machine *m, uint64_t hz, bool present);
/* A signal at one RF socket: power meter, RF counter and the BNC input's trip follow it. */
void machine_set_rf_input(machine *m, uint64_t hz, double mw, bool bnc);
/* A signal at AF INPUT: RMS volts, frequency (0 = none) and SINAD in dB. */
void machine_set_af_input(machine *m, double volts, double hz, double sinad_db);
/* The same without a frequency: RMS volts in front of and behind the notch filter. */
void machine_set_af_volts(machine *m, double volts, double notch_volts);
/*
 * A receiver under test, tuned to the generator, with its loudspeaker output at AF INPUT.
 * sens_dbm is the generator level that gives 12 dB SINAD, slope the rise of the SINAD per dB of
 * level there (1 for a linear receiver, more for FM near its threshold); the SINAD ends at 40 dB.
 * af_volts is the tone's level, as the receiver's volume control sets it.
 */
typedef struct {
    double sens_dbm, slope, af_volts;
} receiver_model;

/* The receiver's output for the generator level: with modulation the tone at tone_hz, without
 * only the noise. Each call scatters the SINAD as a real receiver does, the more the weaker the
 * signal. */
void machine_set_receiver(machine *m, const receiver_model *rx, double level_dbm, double tone_hz, bool modulated);
void machine_set_overheat(machine *m, bool hot);
/* EEPROM of an instrument with ideal analog parts: corrections 1, trims 0, options off. */
void machine_ideal_eeprom(machine *m);
/* Addresses the instrument to talk until it ends a line; returns the line length. */
size_t machine_gpib_read_line(machine *m, uint64_t max_cycles);
void machine_print_screen(const machine *m, FILE *out);

/*
 * The real-time model: what the firmware must wait for takes its time, and the RF generator, the
 * measuring receiver and the AF generator follow the registers the firmware writes. Off by default:
 * then everything is finished at once, and the measured signals come from the functions above alone.
 * The seed varies what is random at power-on (contents of the synthesizer's FIFOs, clock phases) and
 * the noise. Switch it on before the firmware starts, else it misses the firmware's power-on writes.
 * docs/architecture.md describes what is modelled.
 */
void machine_set_realtime(machine *m, bool on, uint32_t seed);
/* FM of the signal set by machine_set_rf_input: peak deviation and tone. */
void machine_set_rf_modulation(machine *m, double khz, double tone_hz);
/* For tests: at the next step of the modulation tone the audio counter misses edges, and gives an edge of its own
 * extra_edge_us after the step (0 for none), whose short part the firmware may miss. */
void machine_af_counter_disturb(machine *m, int missed_edges, double extra_edge_us, bool part_lost);
/* The discriminator's noise without a signal: its highest peaks, as a deviation. */
void machine_set_noise(machine *m, double khz);
/* A receiver under test at AF INPUT: the generator's modulation tone with this level and SINAD, and
 * only the noise while the modulation is off. Real-time model only. */
void machine_set_af_receiver(machine *m, double volts, double sinad_db);
/* Key contacts open and close at random for this long after a key is pressed and after it is released. */
void machine_set_key_bounce(machine *m, double ms);
void machine_set_key_worn(machine *m, uint8_t eighths); /* a held key reads open in this many looks of eight */
void machine_set_key_row_fall(machine *m, double us); /* a row pulled low by a column change falls this slowly */

/* States of Am9513 counter 2 from which the firmware has to get the RF counter running. */
typedef enum {
    GATE_STOPPED_OPEN,   /* never finishes */
    GATE_DELAY,          /* started, the gate is still closed */
    GATE_FIRST_TC,       /* in the overflow that opens the gate */
    GATE_SECOND_TC,      /* in the overflow that closes it */
    GATE_OPEN,           /* counting */
    GATE_STOPPED_CLOSED  /* finished, as after a normal measurement */
} gate_state;
void machine_set_gate(machine *m, gate_state state);

/* What the real-time model works out from the registers. */
typedef struct {
    bool generator_locked;           /* the dividers hold a valid frequency that fits the band */
    double generator_hz;             /* also when not locked: then an oscillator at its stop */
    double generator_dbm;            /* at the BNC socket; 20 dB less at the N socket */
    double generator_fm_khz, generator_am_percent, generator_tone_hz;
    bool af_generator_locked;
    double af_generator_hz;
    double receiver_hz;              /* oscillator of the measuring receiver, 0 = not programmed */
    double signal_hz, signal_mw;     /* the signal measured now, mW at the power detector */
    double if_hz;                    /* the receiver's IF for it; 110 kHz when tuned exactly */
    bool receiver_tuned;
    bool receiver_set;               /* it is, or will be as soon as its oscillator has got there */
    bool pad_in;                     /* the 20 dB pad in front of RF counter and receiver */
    bool gate_open, gate_running;    /* counter 2 */
    realtime_counts counts;
} machine_state;
void machine_get_state(machine *m, machine_state *state);
void machine_print_state(machine *m, FILE *out);
void machine_clear_counts(machine *m); /* the counts in the state start again at 0 */

#endif
