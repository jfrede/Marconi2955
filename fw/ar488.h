/* The serial port as an AR488 GPIB adapter with this instrument on its bus. */
#ifndef AR488_H
#define AR488_H

/* Call it regularly from the main loop (gpib_poll does). */
void ar488_poll(void);

#endif
