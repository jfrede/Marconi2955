/* GPIB interface: command parser and readings output, on a uPD7210 talker/listener. */
#ifndef GPIB_H
#define GPIB_H

#include <stdint.h>

/* Counts the VARIABLE control for the RV command. */
void gpib_note_knob(int8_t direction);
void gpib_init(void);

/* Call it regularly from the main loop. */
void gpib_poll(void);

/* Redraws the GPIB indicators after the screen has been cleared. */
void gpib_redraw_indicators(void);

/* True if the address switches select talk-only, for a printer. */
uint8_t gpib_talk_only(void);

/* Sends the page of settings and readings to a printer in talk-only mode. */
void gpib_print_page(void);

/* Offers a front panel key press to the interface; returns 1 if the instrument should act on it.
 * In the remote state the keys only report to SK, and HELP returns to local unless locked out. */
uint8_t gpib_front_panel_key(uint8_t code);

/* The numbers the ER command reports for a rejected entry. */
#define ENTRY_ERROR_LEVEL_HIGH 4u
#define ENTRY_ERROR_LEVEL_LOW 5u
#define ENTRY_ERROR_RF_FREQ_RANGE 6u
#define ENTRY_ERROR_INC_TOO_SMALL 10u
#define ENTRY_ERROR_MOD_FREQ_HIGH 13u
#define ENTRY_ERROR_MOD_FREQ_LOW 14u
#define ENTRY_ERROR_AF_LEVEL_UNIT 17u
#define ENTRY_ERROR_MOD_LEVEL_HIGH 18u
#define ENTRY_ERROR_RF_FREQ_UNIT 21u
#define ENTRY_ERROR_LEVEL_INC_UNIT 25u
#define ENTRY_ERROR_MOD_FREQ_UNIT 26u

/* Records a rejected numeric entry, which only matters to a controller in the remote state. */
void gpib_report_entry_error(uint8_t code);

/* Returns 0 while the remote state disables the VARIABLE control (see the EV and DV commands). */
uint8_t gpib_variable_enabled(void);

/*
 * The serial port is a second way in for the same commands. ar488.c presents it to the host
 * as a GPIB adapter with this instrument on its bus, and plays the controller's part through
 * these functions, as the uPD7210 does on the real bus. Each port has its own buffers, remote
 * state and status byte. While a program has the serial port open, the GPIB board is ignored.
 */
typedef enum {
    GPIB_SERIAL_LISTEN,  /* addressed to listen with REN asserted: the remote state */
    GPIB_SERIAL_LOCAL,   /* Go To Local */
    GPIB_SERIAL_LOCKOUT, /* Local Lockout */
    GPIB_SERIAL_REN_OFF, /* REN released: local, and the lockout ends */
    GPIB_SERIAL_CLEAR,   /* Device Clear, or Selected Device Clear */
} gpib_serial_event;

void gpib_serial_signal(gpib_serial_event event);

/* The session of the port (see hal_serial_session) as ar488 sees it, before it takes a byte. A
 * program may open the port while a line from the GPIB board runs: the serial side must start
 * afresh before the first line of that program runs, not after. */
void gpib_serial_session(uint16_t session);

/* One data byte from the controller; eoi marks the last byte of a message. A line runs as soon
 * as it is complete. */
void gpib_serial_receive(uint8_t byte, uint8_t eoi);

/* The next byte of the instrument's answer, or -1 if there is none; *eoi is set with the
 * end byte (LF, or ETX after EX). */
int16_t gpib_serial_send(uint8_t *eoi);

/* 1 while there is no answer yet but one may come: SK waits for a key. */
uint8_t gpib_serial_answer_pending(void);

/* The status byte, as a serial poll reads it. The poll withdraws a service request. */
uint8_t gpib_serial_poll(void);
uint8_t gpib_serial_requesting(void);

/* The address set on the GPIB board's switches; without the board, any address is answered. */
#define GPIB_SERIAL_ANY_ADDRESS 0xFFu
uint8_t gpib_serial_address(void);

#endif
