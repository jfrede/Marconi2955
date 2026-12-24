/* The hidden amateur radio station on the HELP screen. */
#ifndef SHACK_H
#define SHACK_H

void shack_start(void);
void shack_redraw(void);
void shack_poll(void);
void shack_stop(void); /* also releases the AF filter switch for an overload warning */

#endif
