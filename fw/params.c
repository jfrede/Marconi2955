#include "params.h"

#include "hal.h"

#define EEPROM_WRITE_MS 10u

uint8_t param_get(uint16_t address)
{
    return hal_read(address);
}

/* A byte that holds the value already is not written again: that spares the EEPROM, and the wait. */
void param_set(uint16_t address, uint8_t value)
{
    if (hal_read(address) == value)
        return;
    hal_write(address, value);
    hal_delay_ms(EEPROM_WRITE_MS);
}

void param_toggle(uint16_t address)
{
    param_set(address, param_get(address) ? 0u : 1u);
}

#define POWER_ON_RECALL 1u

uint8_t param_power_on_recall(void)
{
    return !param_get(PARAM_STORE_DISABLE) && param_get(PARAM_POWER_ON_RECALL) == POWER_ON_RECALL;
}

/* ON, OFF, RECALL, ON again. */
void param_next_store_state(void)
{
    if (param_get(PARAM_STORE_DISABLE)) {
        param_set(PARAM_STORE_DISABLE, 0);
        param_set(PARAM_POWER_ON_RECALL, POWER_ON_RECALL);
    } else if (param_power_on_recall()) {
        param_set(PARAM_POWER_ON_RECALL, 0);
    } else {
        param_set(PARAM_STORE_DISABLE, 1);
    }
}

uint16_t param_get_word(uint16_t address)
{
    return (uint16_t)(param_get(address) | (uint16_t)param_get((uint16_t)(address + 1u)) << 8);
}

void param_set_word(uint16_t address, uint16_t value)
{
    param_set(address, (uint8_t)value);
    param_set((uint16_t)(address + 1u), (uint8_t)(value >> 8));
}
