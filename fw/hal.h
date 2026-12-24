/* Hardware access layer. Each target (host test, 8085, RP2040) provides these functions. */
#ifndef HAL_H
#define HAL_H

#include <stdint.h>

#ifdef HAL_DIRECT_MEMORY_MAP
/* Targets with memory-mapped registers avoid a function call per access. */
#define hal_read(addr) (*(volatile uint8_t *)(addr))
#define hal_write(addr, value) (*(volatile uint8_t *)(addr) = (value))
#else
uint8_t hal_read(uint16_t addr);
void hal_write(uint16_t addr, uint8_t value); /* in hal_common.c; every target provides hal_poke */
void hal_poke(uint16_t addr, uint8_t value);

/* The last value written to a register that cannot be read back; returns 0 if there was none. */
uint8_t hal_last_written(uint16_t addr, uint8_t *value);
#endif

/* Waits until the screen memory may be written. Interrupts stay off until hal_screen_done(), because
 * a character that is written late lands at another place. */
void hal_screen_wait(void);
void hal_screen_done(void);
void hal_delay_ms(uint16_t ms);
void hal_delay_us(uint16_t us);

/* Milliseconds since start; wraps around. Times the calling tones. */
uint32_t hal_millis(void);

/*
 * Microseconds since start; wraps around after 71 minutes, so compare differences. For waits that must
 * not block: note the time and come back. hal_write may return before its bus cycle has run (on the
 * RP2350 up to three cycles of 3.6 us may still be on their way), so allow 20 us more than the
 * hardware needs. hal_read and the hal_delay functions wait for what was written before.
 */
uint32_t hal_micros(void);

/* Stops in a boot loader that takes new firmware. Returns on a target that has none. */
void hal_boot_loader(void);

/*
 * A sign of life for the watchdog of the board. It starts the firmware again after HAL_HANG_MS without one: a
 * firmware that hangs would leave the RF generator on and the keys dead. The main loop gives a sign in each
 * pass, and a GPIB line before each of its commands, as it may hold many slow ones. What runs in between takes
 * 0.6 s at most, or 4.6 s for a whole new screen without the line sync, after a fault on the video board.
 */
#define HAL_HANG_MS 8000u
void hal_alive(void);

/* 1 if the watchdog started the firmware this time. */
uint8_t hal_restarted_after_hang(void);

/*
 * The serial port (USB on the RP2350 board), which takes the GPIB commands too (see ar488.c).
 * A target without one returns -1 from hal_serial_read and 0 from hal_serial_session.
 */
int16_t hal_serial_read(void); /* the next byte from the host, or -1 */
uint16_t hal_serial_write(const uint8_t *data, uint16_t length); /* returns the bytes taken */
/* 0 while no program on the host has the port open, otherwise a number that changes each time one
 * opens it, so that a port closed and opened again between two calls is noticed too. What came in
 * before the port was opened is not returned by hal_serial_read. */
uint16_t hal_serial_session(void);

/*
 * A store of the board for data of this one instrument that has no place in its EEPROM: the frequency
 * response of the RF generator (response.c). An erased byte reads 0xFF. hal_store_write erases the whole
 * store and writes length bytes from its start, none to erase only; it returns 1 when the store holds
 * them. On the RP2350 board it is the last 4 KB sector of the flash: the processor cannot run from flash
 * while it is erased and written, so everything stops for about 50 ms, at worst 0.5 s, and the bus is
 * idle. Only for a command that asks for it. A target without a store reads 0xFF and returns 0.
 */
#define HAL_STORE_SIZE 4096u
void hal_store_read(uint16_t offset, uint8_t *data, uint16_t length);
uint8_t hal_store_write(const uint8_t *data, uint16_t length);

/* Debug messages on the serial port, between the replies: 0 off, 1 on (GPIB command DG). */
void hal_debug_output(uint8_t on);

/* A debug message, sent only while they are on. */
void hal_debug(const char *format, ...) __attribute__((format(printf, 1, 2)));

#endif
