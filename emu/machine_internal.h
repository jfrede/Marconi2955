/* Registers and helpers shared by machine.c and realtime.c. Not for the users of the machine. */
#ifndef MACHINE_INTERNAL_H
#define MACHINE_INTERNAL_H

#include "machine.h"

enum {
    REG_SYNTH_BAND = 0xE000,
    REG_SYNTH_DATA = 0xE001,   /* dividers of the RF synthesizer; bit 7: the 10 dB pad is out */
    REG_RF_DATA = 0xE004,      /* RF counter digit */
    REG_RF_SELECT = 0xE005,    /* RF counter digit number, in the high nibble; words for the receiver */
    REG_RF_CONTROL = 0xE006,   /* AA16 */
    REG_AF_COUNT_LOW = 0xE010, /* AF generator: frequency, and the words for its PLL */
    REG_AF_COUNT_HIGH = 0xE011,
    REG_AF_LEVEL = 0xE012,     /* variable oscillator */
    REG_MOD_LEVEL = 0xE013,    /* fixed 1 kHz source */
    REG_AF_SWITCHING = 0xE015,
    REG_ROUTING = 0xE016,
    REG_ATTEN = 0xE017,        /* coarse attenuator, socket changeover, power range */
    REG_OUTPUT_MODE = 0xE01A,  /* bits 7-6: level DAC, low bits; low nibble: FM, AM or no modulation */
    REG_LEVEL_DAC = 0xE01B,
    REG_ROWS = 0xE022,
    REG_COLS = 0xE023,
    REG_LEDS = 0xE024,
    REG_CHAR = 0xE025,
    REG_ADDRLO = 0xE026,
    REG_ADDRHI = 0xE027,
    REG_AF_FILTER = 0xE03B,    /* bits 7-6: power meter range */
    REG_METER_PATH = 0xE03D,
    REG_METER_RANGE = 0xE03E,
    /* uPD7210: read/write meanings differ per register */
    REG_GPIB_SWITCH = 0xE040,
    REG_GPIB_DATA = 0xE048,
    REG_GPIB_ISR1 = 0xE049,
    REG_GPIB_ISR2 = 0xE04A,
    REG_GPIB_STATUS_BYTE = 0xE04B, /* the serial poll mode register */
    REG_GPIB_ADDR = 0xE04C,
    REG_GPIB_AUX = 0xE04D,
    REG_ADC = 0xE800,          /* ADC0809: write starts a conversion, read returns it */
    REG_TIMER_DATA = 0xEA00,   /* Am9513 data port */
    REG_TIMER_CONTROL = 0xEA01, /* Am9513 command and status port */
    REG_CONTROL = 0xEE00
};

#define ADC_INPUTS 4u

#define TIMER_OUT2 0x04u
#define RF_CONTROL_FINE 0x04u
#define RF_CONTROL_POWER_RANGE 0x08u
#define ATTEN_N_MEASURES 0x10u
#define ATTEN_POWER_RANGE 0x08u
#define N_PAD_FACTOR 100.0

#define KEY_IRQ_CLEAR_BIT 0x20u
#define STATUS_OVERLOAD 0x01u
#define STATUS_SETTLED 0x04u
#define STATUS_AF_CLOCK 0x18u

#define COUNTER_NO_EDGES 2u    /* counter 3 stays here while no edges arrive */
#define AF_TRIGGER_MIN_VOLTS 0.0005

static inline uint8_t reg(const machine *m, uint16_t address)
{
    return m->io[address - IO_BASE];
}

/* The line sync in bit 7 of the status input. */
uint8_t machine_sync_bit(const machine *m);
bool machine_bnc_tripped(const machine *m);
/* What the power meter's ADC input gets for a power at the detector, in ADC counts. */
double machine_power_counts(const machine *m, double mw);
/* Volts per ADC count of the voltmeter range selected now; 0 for a pattern that is no range. */
double machine_volts_per_count(const machine *m);
/* Volts behind the notch filter for a tone with that much noise and distortion (volts). */
double machine_notch_volts(double tone_volts, double hz, double rest_volts);

/* ---- realtime.c ---- */

/* Works out what happened up to the present; before a register changes and whenever one is read. */
void rt_run(machine *m);
/* The same for a write to this address, which may also change what the analog circuits see. */
void rt_before_write(machine *m, uint16_t address);
/* Called with the new value stored; true if the register needs nothing else. */
bool rt_write(machine *m, uint16_t address, uint8_t before);
/* False for a register that does not depend on time. */
bool rt_read(machine *m, uint16_t address, uint8_t *value);
/* Before and after an input signal changes. */
void rt_before_input(machine *m);
void rt_after_input(machine *m);
void rt_press_key(machine *m, int row, int col, uint64_t hold);
/* The key contacts up to the present; sets the latch behind RST 6.5. */
void rt_run_keys(machine *m);

#endif
