/* State of the real-time model in realtime.c. machine.h has the functions for its users. */
#ifndef REALTIME_H
#define REALTIME_H

#include <stdbool.h>
#include <stdint.h>

#define CHAIN_FIFO_SIZE 16
#define CHAIN_DIGITS 7
#define CHAIN_LINES 7
#define KEY_CONTACTS 4

/* An RF signal as it reaches the measuring side. */
typedef struct {
    double hz;                       /* 0 = none */
    double mw;                       /* at the power detector, behind the pad of the N socket */
    double fm_khz, am_percent, tone_hz;
} rf_signal;

/* Counter 2 of the Am9513, the gate of the RF counter. */
typedef struct {
    uint16_t mode, load, hold;       /* its registers */
    uint16_t count;
    bool armed;
    bool in_tc;                      /* overflow; lasts until the next clock edge */
    bool hold_next;                  /* the next overflow reloads from HOLD, else from LOAD */
    bool stop_after_tc;
    bool out;                        /* status bit 2; the RF counter's gate is open while it is low */
    bool clock_enabled;              /* EE00 bit 0 */
    uint64_t at;                     /* worked out up to this T-state */
} gate_counter;

/* One of the two chains of a FIFO and a divider chip in the RF synthesizer. */
typedef struct {
    uint8_t fifo[CHAIN_FIFO_SIZE], waiting;
    uint8_t out;                     /* the FIFO's output keeps the last digit when it runs empty */
    uint8_t digit[CHAIN_DIGITS];     /* what the divider works with */
} chain_half;

typedef struct {
    chain_half half[2];              /* coarse and fine digits */
    uint8_t state;                   /* of the read cycle, 0-7; rests in 6 */
    uint64_t clock_at;               /* next edge of the programme clock */
    uint8_t written, lines;          /* bits 6-0 of the register, and what has reached the chain */
    uint64_t changed_at[CHAIN_LINES];
} divider_chain;

/* The time between two edges of the audio signal, as counter 3 sees it. */
typedef struct {
    double phase;                    /* since the last edge, in periods */
    double count;                    /* clocks since the last edge */
    bool overflowed;                 /* no edge for a whole count; it stands still */
    bool tens;                       /* counts over ten periods; kept until the signal is low enough */
    bool had_signal;
    int partials;                    /* counts after a pause that cover only a part of ten periods */
    int settling;                    /* single periods after a pause that the filters still pull */
    uint64_t tail_at;                /* one more edge after the end of a signal, 0 for none */
    bool slow;                       /* after that edge on the slow clock until the next signal */
    double last_hz;                  /* of the signal before */
    bool keep_tens;                  /* between 880 and 895 Hz: stays on ten periods, chosen at each step */
    uint64_t glitch_at;              /* an edge of its own after a large step down, 0 for none */
    bool glitch_lost;                /* the firmware misses its short part */
    int force_missed;                /* for tests: at the next step, edges missed */
    double force_glitch_us;          /* for tests: at the next step, an edge of its own this much later */
    bool force_glitch_lost;
    uint16_t hold;
} period_counter;

typedef struct {
    int row, col;
    uint64_t press, release;         /* both 0 = not used */
} key_contact;

/* What went wrong or may go wrong on the bus, since the start or machine_clear_counts. */
typedef struct {
    uint32_t conversions;            /* ADC conversions started */
    uint32_t aborted;                /* by the next start */
    uint32_t read_unfinished;        /* reads while a conversion ran, which return the one before */
    uint32_t switched;               /* path or range switched while a conversion ran */
    uint32_t gate_starts;            /* of counter 2 */
    uint32_t gate_restarts;          /* of these, while it was still running */
    uint32_t synth_cycles;           /* read cycles of the divider chain */
    uint32_t synth_digits_lost;      /* pushed into a full FIFO */
} realtime_counts;

typedef struct {
    bool on;
    uint32_t random;
    realtime_counts counts;

    /* set by the script */
    double noise_khz;                /* highest peaks of the discriminator's noise without a signal */
    uint64_t bounce;                 /* how long key contacts bounce, in T-states */
    uint8_t worn_eighths;            /* a held key reads open in this many looks of eight while one column is raised */
    uint32_t worn_reads;
    uint64_t row_fall;               /* how long a row takes to fall when a column change pulls it low, in T-states */
    uint8_t columns_before;          /* the columns before the last change, and when it came */
    uint64_t columns_changed_at;

    /* ADC0809 and what feeds it */
    bool adc_busy;
    uint8_t adc_input, adc_next;
    uint64_t adc_done_at;
    double rms_square;               /* output of the RMS converter, in ADC counts, squared */
    double peak;                     /* of the peak detectors, in ADC counts */
    uint8_t source;                  /* what the switches in front of the filters let through */
    double source_counts;            /* its peaks, in counts of the voltmeter's range */
    double source_rest_volts;        /* a rest of the one before */
    double noise_peak, noise_hz;     /* the noise now: a part of noise_khz, and its zero crossings */
    uint64_t noise_until;
    uint64_t analog_at;              /* detectors and counter 3 are worked out up to this T-state */
    uint64_t settled_at;             /* end of the settling time, EE00 bit 2 */

    /* Am9513: data pointer, and the registers that matter here */
    uint8_t timer_group, timer_element, timer_low;
    bool timer_high_byte;
    uint16_t timer_master;
    gate_counter gate;
    period_counter period;

    /* RF counter */
    double rf_count;                 /* since it was cleared */
    rf_signal signal;                /* what is measured now */
    bool signal_valid;               /* false: work it out again */
    bool signal_from_generator;
    double generator_set_hz;         /* where the generator drifts to, and since when */
    uint64_t generator_set_at;

    divider_chain chain;
    uint8_t receiver_pll[8], af_pll[8]; /* latches of the two MC145145 */
    double receiver_step_hz;         /* how far its oscillator stood from the new frequency at the last change, and when */
    uint64_t receiver_changed_at;
    double receiver_error_hz;        /* how far it stands from it now */
    bool receiver_moves;

    key_contact keys[KEY_CONTACTS];
    bool key_line;                   /* a row is pulled low */
    double key_charge;               /* of the capacitor in front of the latch: 0 for an open key line, 1 for a row pulled low long ago */
    uint64_t key_charge_at;
    uint64_t keys_at;
} realtime_model;

#endif
