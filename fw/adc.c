#include "adc.h"

#include "hal.h"

#define CONVERSION_US 500u /* 0.3 ms at 250 kHz, 20 us for the write to get to the bus, and a reserve */

static uint32_t started_at;
static uint8_t running;

void adc_start(uint16_t input)
{
    hal_write(input, 0);
    started_at = hal_micros();
    running = 1;
}

uint8_t adc_done(void)
{
    if (running && (uint32_t)(hal_micros() - started_at) >= CONVERSION_US)
        running = 0; /* remembered, because the clock wraps around */
    return !running;
}

uint8_t adc_read_and_start(uint16_t next_input)
{
    uint8_t value = hal_read(ADC_RMS); /* every address returns the same result */

    adc_start(next_input);
    return value;
}
