/* 40 x 32 character screen. */
#ifndef SCREEN_H
#define SCREEN_H

#include <stdint.h>

#define SCREEN_COLS 40
#define SCREEN_ROWS 32
#define SCREEN_UNDERLINE 35u
#define SCREEN_CURSOR 0xDCu /* marks the next position under a keypad entry */
#define SCREEN_MILLI 39u /* character code of the small m */
#define SCREEN_OHM "&" /* the character generator has the omega at the code of & */
#define SCREEN_REVERSE_TOP 59u /* top edge of reverse-field text, in the row above it */

/* Box characters. A box beside a mode key ends in a tip that points at the key: its corners on the right lead to the
 * tip, which sits in the middle row, in the column after them. */
#define SCREEN_BOX_TOP_LEFT 0x3Cu
#define SCREEN_BOX_BOTTOM_LEFT 0x3Eu
#define SCREEN_BOX_SIDE 0x3Fu
#define SCREEN_BOX_HORIZONTAL 0x40u
#define SCREEN_BOX_TOP_RIGHT 0x5Bu
#define SCREEN_BOX_BOTTOM_RIGHT 0x5Cu
#define SCREEN_BOX_TIP 0x5Du

/* While off, screen_put writes nothing; for the GPIB command that stops the display updating. */
void screen_set_output(uint8_t on);
uint8_t screen_output(void);

/*
 * Drawing goes to a copy of the screen. screen_flush sends what differs from what was sent last,
 * for at most about 2 ms, and goes on with the next call; call it once per pass of the main
 * loop. screen_flush_all sends everything: before a wait of some length, a restart, and for
 * whoever reads the screen memory.
 */
void screen_flush(void);
void screen_flush_all(void);

/* All cells blank and none known to be sent: the first drawing after power-on or a reset. */
void screen_reset(void);

/* Whoever writes a register by its address (GPIB PO, the service menus) tells it here: if that was
 * the screen memory, everything is sent again. */
void screen_register_written(uint16_t address);

/* Blank, and all of it sent again, which also heals what was written to the memory from outside. */
void screen_clear(void);
void screen_put(uint8_t col, uint8_t row, uint8_t code);

/* Prints ASCII text, translated to the instrument's character codes. */
void screen_print(uint8_t col, uint8_t row, const char *text);

/* Prints upper-case text in reverse field; row must be at least 1. */
void screen_print_reverse(uint8_t col, uint8_t row, const char *text);

/* The arrow-shaped box of a mode key beside the screen; position 0 is the top key. */
void screen_softkey_box(uint8_t position, uint8_t width);

/*
 * A frame around the cells between left and right, top and bottom. The character set has
 * corners only for the left side (those of the soft key boxes), so the right edge is a line
 * from the top row to the bottom row.
 */
void screen_frame(uint8_t left, uint8_t top, uint8_t right, uint8_t bottom);

#endif
