/* RF synthesizer control and modulation tracking. */
#ifndef SYNTH_H
#define SYNTH_H

#include <stdint.h>

/* Prepares the dividers for the first frequency, at power-on and on a device clear. Takes 23 ms, in
 * which the generator's frequency is undefined, so set the level before. */
void synth_init(void);

/* After something else wrote to the synthesizer data register (GPIB command PO, the register menu):
 * prepares the dividers again and loads the frequency set last. Keeps the attenuator pad in bit 7. */
void synth_recover(void);

/* Programs the synthesizer for an RF frequency given in 10 Hz units. Takes 1.8 ms. */
void synth_set_frequency(int32_t freq_10hz);

/* Sets bit 7 of the synthesizer data register, which drives an attenuator pad. */
void synth_set_aux(uint8_t high);

/* Selects AM or FM tracking and sets the modulation bits of the routing register.
 * PM is tracked as FM. */
void synth_set_modulation(uint8_t am, uint8_t pm, uint8_t routing_high_bit);

/* Recalculates the tracking DAC after a level or modulation change. */
void synth_update_tracking(void);

/* Routing while the instrument measures a transmitter. */
void synth_set_transmit(uint8_t transmit);

/* Range bits for the AF generator level. */
void synth_set_af_range(uint8_t bits);

#endif
