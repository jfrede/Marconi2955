/*
 * Marconi 2955 emulator, command line front end.
 *
 * Usage: emu2955 --rom FILE [--eeprom FILE] [--settings FILE] [--trace FILE]
 *                [--script FILE | --cycles N]
 *
 * Script commands, one per line. "fw/build/test_fw script" plays the same scripts with the open
 * firmware; it knows all commands except those marked with a star.
 *
 * Running and operating:
 *   run N          run N CPU T-states (0.4 us each)
 *   key ROW COL    press a key (0-7, 0-7) for a default hold time
 *   knob +1|-1     one VARIABLE knob step
 *   gpib TEXT      send TEXT and LF to the instrument over GPIB
 *   gpibread N     read lines from the instrument until it has no more data;
 *                  N is the T-state limit per line
 *   remote 0|1     leave or enter the GPIB remote state
 *   lockout 0|1    local lockout off or on
 *   spoll          print the status byte of a serial poll
 *   runto ADDR N * run until the program counter reaches ADDR, at most N T-states
 *
 * Output:
 *   screen         print the screen
 *   rawscreen A B  print the character codes of rows A to B
 *   expect ROW TEXT [+-TOLERANCE]
 *                  report a failure unless the row contains TEXT, in the letters "screen" prints; at
 *                  the end of the script the program then returns an error. With a tolerance, the
 *                  last number in TEXT may be off by that much. With "state" instead of a row it
 *                  looks for TEXT in the lines the "state" command prints. A text that is not there
 *                  gets 20 ms to appear, as the firmware may be drawing it at this moment
 *   leds           print the front panel LED latch (E024)
 *   settings       print EC00-EC3F in the layout of the GPIB SV command
 *   peek ADDR      print one memory byte (hex address)
 *   stat *         print CPU state and I/O statistics
 *   watch ADDR *   count reads of ADDR per program counter
 *   watchlist *    print the counts collected by watch
 *
 * Signals and hardware:
 *   rfin HZ MW BNC [KHZ [TONE]]
 *                  apply HZ hertz and MW milliwatts to the N (BNC 0) or BNC (1) socket; from then
 *                  on the power meter and RF counter follow the signal model. KHZ is the deviation
 *                  of its FM, TONE the tone in hertz (1000); both need the real-time model
 *   rf HZ|off      apply a signal of HZ hertz to the RF counter, or remove it
 *   afin V HZ DB   apply V volts at HZ hertz with DB dB SINAD to AF INPUT
 *   vin V [VN]     apply V volts to the voltmeter, VN volts behind the notch filter
 *   adc CH VALUE   set ADC input CH (0 peak, 1 trough, 2 RMS, 3 horizontal shift); with the
 *                  real-time model only input 3, the others follow the signals
 *   timer N VALUE  set the hold register value of Am9513 counter N (1-5)
 *   status VALUE   set the static bits (6-0) of the EE00 status input
 *   overheat 0|1   the N socket pad reports too hot
 *   ideal          load the EEPROM of an instrument with ideal analog parts
 *
 * Real-time model (docs/architecture.md). "realtime" comes first, before the first "run", so that the
 * model sees what the firmware writes at power-on:
 *   realtime 0|1 [SEED]  switch it off or on. SEED varies what is random at power-on, and the noise
 *   noise KHZ      highest peaks of the discriminator's noise while the receiver has no signal (18)
 *   receiver V DB  a receiver under test at AF INPUT: V volts at the modulation frequency of the
 *                  generator with DB dB SINAD, and only the noise while the modulation is off
 *   counter2 N     put Am9513 counter 2, the gate of the RF counter, into a state: 0 stopped with the
 *                  gate open, 1 started with the gate still closed, 2 in the overflow that opens the
 *                  gate, 3 in the one that closes it, 4 running with the gate open, 5 stopped with
 *                  the gate closed
 *   bounce MS      key contacts bounce for MS milliseconds when pressed and when released
 *   state          print what the model makes of the registers: frequency, level and modulation of the
 *                  RF generator with the digits its dividers really hold, the AF generator, the
 *                  measuring receiver and its IF, counter 2 with how often it was started and how
 *                  often of these while it was running, and the ADC with conversions aborted or read
 *                  too early. The counts are those since the last "state".
 *
 * In the self test the generator feeds the measuring side through the switches the firmware sets;
 * nothing needs to be connected for it.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"
#include "script.h"

#define KEY_HOLD_CYCLES 200000u

static void print_stat(const machine *m)
{
    const cpu8085 *c = &m->cpu;
    printf("cycles=%" PRIu64 " pc=%04X sp=%04X ie=%d mask=%X halted=%d rom_writes=%" PRIu64
           " eeprom_writes=%" PRIu64 " leds=%02X\n",
           c->cycles, c->pc, c->sp, c->ie, c->mask, c->halted, m->rom_writes, m->eeprom_writes, m->leds);
    printf("irq 5.5=%u 6.5=%u 7.5=%u sod=%d\n", c->irq_count[0], c->irq_count[1], c->irq_count[2], c->sod);
    if (c->bad_opcode)
        printf("undocumented opcode at %04X\n", c->bad_pc);
    printf("io reads:");
    for (unsigned a = 0; a < IO_SIZE; a++)
        if (m->io_reads[a])
            printf(" %04X:%u", IO_BASE + a, m->io_reads[a]);
    printf("\nio writes:");
    for (unsigned a = 0; a < IO_SIZE; a++)
        if (m->io_writes[a])
            printf(" %04X:%u", IO_BASE + a, m->io_writes[a]);
    printf("\n");
}

static int run_script(machine *m, const char *path)
{
    char line[128], cmd[16];
    int status = 0;
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        return 1;
    }
    while (fgets(line, sizeof line, f)) {
        unsigned long long n;
        int a, b;
        script_result result = script_run_line(m, line, machine_run);

        if (result == SCRIPT_FAILED)
            status = 1;
        if (result != SCRIPT_UNKNOWN)
            continue;
        if (sscanf(line, "%15s", cmd) != 1)
            continue;
        if (!strcmp(cmd, "key") && sscanf(line, "%*s %d %d", &a, &b) == 2) {
            machine_press_key(m, a, b, KEY_HOLD_CYCLES);
        } else if (!strcmp(cmd, "knob") && sscanf(line, "%*s %d", &a) == 1) {
            machine_knob(m, a);
        } else if (!strcmp(cmd, "stat")) {
            print_stat(m);
        } else if (!strcmp(cmd, "watch") && sscanf(line, "%*s %x", (unsigned *)&a) == 1) {
            m->watch_addr = (uint16_t)a;
        } else if (!strcmp(cmd, "watchlist")) {
            for (unsigned pc = 0; pc < 0x10000; pc++)
                if (m->watch_hits[pc])
                    printf("watch %04X read near %04X: %u\n", m->watch_addr, pc, m->watch_hits[pc]);
        } else if (!strcmp(cmd, "runto") && sscanf(line, "%*s %x %llu", (unsigned *)&a, &n) == 2) {
            if (!machine_run_to(m, (uint16_t)a, n))
                printf("runto %04X: timeout\n", (unsigned)a);
        } else if (!strcmp(cmd, "peek") && sscanf(line, "%*s %x", (unsigned *)&a) == 1) {
            printf("%04X=%02X\n", (unsigned)a, m->cpu.read(m, (uint16_t)a));
        } else if (!strcmp(cmd, "gpibread") && sscanf(line, "%*s %llu", &n) == 1) {
            int empty = 0;
            while (empty < 2) {
                size_t got = machine_gpib_read_line(m, n);
                fwrite(m->gpib_out, 1, got, stdout);
                empty = got <= 1 ? empty + 1 : 0;
            }
        } else {
            fprintf(stderr, "bad script line: %s", line);
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return status;
}

int main(int argc, char **argv)
{
    static machine m;
    const char *rom = NULL, *eeprom = NULL, *settings = NULL, *script = NULL, *trace = NULL;
    unsigned long long cycles = 20000000;

    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--rom"))
            rom = argv[i + 1];
        else if (!strcmp(argv[i], "--eeprom"))
            eeprom = argv[i + 1];
        else if (!strcmp(argv[i], "--settings"))
            settings = argv[i + 1];
        else if (!strcmp(argv[i], "--script"))
            script = argv[i + 1];
        else if (!strcmp(argv[i], "--trace"))
            trace = argv[i + 1];
        else if (!strcmp(argv[i], "--cycles"))
            cycles = strtoull(argv[i + 1], NULL, 0);
        else {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            return 1;
        }
    }
    if (!rom) {
        fprintf(stderr, "usage: %s --rom FILE [--eeprom FILE] [--settings FILE] [--trace FILE]"
                        " [--script FILE | --cycles N]\n", argv[0]);
        return 1;
    }

    machine_init(&m);
    if (!machine_load(rom, m.rom, ROM_SIZE, true)) {
        fprintf(stderr, "cannot load ROM image: %s\n", rom);
        return 1;
    }
    if (eeprom && !machine_load(eeprom, m.eeprom, sizeof m.eeprom, true)) {
        fprintf(stderr, "cannot load EEPROM image: %s\n", eeprom);
        return 1;
    }
    if (settings && !machine_load_settings(&m, settings)) {
        fprintf(stderr, "cannot load settings: %s\n", settings);
        return 1;
    }
    if (trace && !(m.trace = fopen(trace, "w"))) {
        perror(trace);
        return 1;
    }

    int status = 0;
    if (script) {
        status = run_script(&m, script);
    } else {
        machine_run(&m, cycles);
        print_stat(&m);
        machine_print_screen(&m, stdout);
    }
    if (m.trace)
        fclose(m.trace);
    return status;
}
