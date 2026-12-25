/* Parts of the RP2350 hardware layer that only this target uses. */
#ifndef HAL_RP2350_H
#define HAL_RP2350_H

#include <stdbool.h>
#include <stdint.h>

void bus_init(void);
void bus_flush(void);

/* Writes without the protection of the calibration data; for the bus test only. */
void bus_write(uint16_t addr, uint8_t value);

/*
 * With HAL_PROTECT_EEPROM=1, writes to the calibration data in the EEPROM are refused and logged; the
 * user's own data may be written (see nonvolatile.h). The bus test is built so, the firmware is not.
 */
void hal_allow_calibration_writes(bool allow);
uint32_t hal_refused_writes(void);

/*
 * A debug message on the USB serial port, after "# " so that a program can tell it from the
 * instrument's replies. On by default; the firmware switches it off at start, since the port
 * carries the GPIB commands, and the GPIB command DG1 switches it on (hal_debug_output).
 */
void debug_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));

#endif
