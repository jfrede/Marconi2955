/* The ADC, which the voltmeter and the transmitter test share. */
#ifndef ADC_H
#define ADC_H

#include <stdint.h>

/* Inputs: writing to an address starts a conversion. */
#define ADC_PEAK_POS 0xE800u
#define ADC_PEAK_NEG 0xE801u
#define ADC_RMS 0xE802u          /* or the power, depending on the path selected */
#define ADC_AUX 0xE803u

/* Starts a conversion. One that is still running is lost. */
void adc_start(uint16_t input);

/*
 * 1 when the last conversion has finished, which no status bit shows. Until then a read gives the
 * result of the one before, and the path and range must stay as they are.
 */
uint8_t adc_done(void);

/* Returns the result of the last conversion and starts the next one. Only after adc_done. */
uint8_t adc_read_and_start(uint16_t next_input);

#endif
