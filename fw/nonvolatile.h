/* Which addresses of the EEPROM and the NOVRAM hold the user's own data, as opposed to calibration. */
#ifndef NONVOLATILE_H
#define NONVOLATILE_H

#include <stdint.h>

#define EEPROM_FIRST 0xF000u
#define EEPROM_LAST 0xF7FFu

/*
 * What the firmware may write in normal use. Everything else in the EEPROM is calibration data, or
 * of unknown use, and is refused unless the calibration is meant (hal_allow_calibration_writes).
 */
static inline uint8_t nonvolatile_user_data(uint16_t addr)
{
    static const uint16_t ranges[][2] = {
        {0xEC00u, 0xEC3Fu}, /* NOVRAM: the current settings */
        {0xF000u, 0xF680u}, /* 37 stored settings of 45 bytes */
        {0xF68Du, 0xF693u}, /* external attenuators, AF generator attenuator, power-on recall */
        {0xF6B8u, 0xF6BEu}, /* parameters, STORE lock, last self test failures */
        {0xF6E0u, 0xF6FFu}, /* user-defined tones */
        {0xF7A8u, 0xF7A9u}, /* accessories */
    };

    for (uint8_t i = 0; i < sizeof ranges / sizeof ranges[0]; i++)
        if (addr >= ranges[i][0] && addr <= ranges[i][1])
            return 1;
    return 0;
}

#endif
