/* The script commands that are the same in every program that plays scripts. */
#ifndef SCRIPT_H
#define SCRIPT_H

#include <stdbool.h>
#include <stdint.h>

#include "machine.h"

typedef enum {
    SCRIPT_DONE,
    SCRIPT_UNKNOWN, /* not one of these commands, or with wrong arguments */
    SCRIPT_FAILED   /* an "expect" was not met; it has been reported on standard output */
} script_result;

/* Lets the firmware run for that many T-states: machine_run(), or the main loop of the open firmware. */
typedef void script_run(machine *m, uint64_t cycles);

/* Runs one line. Blank lines and comments are done. The commands are described in main.c. */
script_result script_run_line(machine *m, const char *line, script_run *run);

#endif
