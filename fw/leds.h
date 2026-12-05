/* Front panel LEDs beside the modulation keys and the RF sockets. */
#ifndef LEDS_H
#define LEDS_H

#include <stdint.h>

#define LED_AM 0x80u
#define LED_PM 0x40u
#define LED_FM 0x20u
#define LED_N 0x10u
#define LED_BNC 0x08u
#define LEDS_MODULATION (LED_AM | LED_PM | LED_FM)
#define LEDS_SOCKETS (LED_N | LED_BNC)
#define LEDS_ALL (LEDS_MODULATION | LEDS_SOCKETS)

/* Changes the LEDs in mask to value and leaves the others as they are. The hardware is
 * only written when something changes, or on the first call. */
void leds_set(uint8_t mask, uint8_t value);

#endif
