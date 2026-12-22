#include "response.h"

#include "hal.h"
#include "nonvolatile.h"

/*
 * The table in the store, little endian (docs/data-formats.md):
 *   0  4  magic "FRSP"
 *   4  2  format version, 1
 *   6  2  number of points n
 *   8  4  fingerprint of the instrument it was written in
 *  12  6n points: frequency in kHz (4 bytes), correction in 0.01 dB (2 bytes, signed)
 *  12+6n  4  CRC-32 of all bytes before
 */
#define FORMAT_VERSION 1u
#define HEADER_SIZE 12u
#define POINT_SIZE 6u
#define CRC_SIZE 4u
#define IMAGE_SIZE(points) (HEADER_SIZE + (points) * POINT_SIZE + CRC_SIZE)
#define IMAGE_MAX IMAGE_SIZE(RESPONSE_MAX_POINTS)

#define FINGERPRINT_FIRST 0xF717u
#define FINGERPRINT_LAST 0xF7FFu

static const uint8_t magic[4] = {'F', 'R', 'S', 'P'};

typedef struct {
    uint32_t khz;
    int16_t correction;
} point;

static struct {
    response_state state;
    uint8_t enabled;
    uint8_t count;
    point points[RESPONSE_MAX_POINTS];
    uint32_t stored_fingerprint;
} table;

static struct {
    uint8_t count;
    uint8_t spoiled;
    point points[RESPONSE_MAX_POINTS];
} stage;

static uint32_t crc32_add(uint32_t crc, uint8_t byte)
{
    crc ^= byte;
    for (uint8_t bit = 0; bit < 8u; bit++)
        crc = crc & 1u ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    return crc;
}

static uint32_t crc32(const uint8_t *data, uint16_t length)
{
    uint32_t crc = 0xFFFFFFFFu;

    for (uint16_t i = 0; i < length; i++)
        crc = crc32_add(crc, data[i]);
    return ~crc;
}

uint32_t response_fingerprint(void)
{
    uint32_t crc = 0xFFFFFFFFu;

    for (uint16_t addr = FINGERPRINT_FIRST; addr <= FINGERPRINT_LAST; addr++)
        if (!nonvolatile_user_data(addr))
            crc = crc32_add(crc, hal_read(addr));
    return ~crc;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static void put32(uint8_t *p, uint32_t value)
{
    for (uint8_t i = 0; i < 4u; i++)
        p[i] = (uint8_t)(value >> (8u * i));
}

static void put16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

/* A point may follow the one before it: frequencies rise, corrections stay within the limit. */
static uint8_t point_valid(const point *before, uint32_t khz, int32_t correction)
{
    if (khz == 0 || khz > RESPONSE_MAX_KHZ || correction < -RESPONSE_LIMIT || correction > RESPONSE_LIMIT)
        return 0;
    return !before || khz > before->khz;
}

void response_load(void)
{
    static uint8_t image[IMAGE_MAX];
    uint16_t count;

    table.state = RESPONSE_NONE;
    table.enabled = 1;
    table.count = 0;
    table.stored_fingerprint = 0;

    hal_store_read(0, image, HEADER_SIZE);
    for (uint8_t i = 0; i < sizeof magic; i++)
        if (image[i] != magic[i])
            return;
    table.state = RESPONSE_INVALID;
    count = get16(image + 6);
    if (get16(image + 4) != FORMAT_VERSION || count < RESPONSE_MIN_POINTS || count > RESPONSE_MAX_POINTS)
        return;
    hal_store_read(0, image, (uint16_t)IMAGE_SIZE(count));
    table.stored_fingerprint = get32(image + 8);
    for (uint16_t i = 0; i < count; i++) {
        const uint8_t *p = image + HEADER_SIZE + i * POINT_SIZE;

        table.points[i].khz = get32(p);
        table.points[i].correction = (int16_t)get16(p + 4);
    }
    table.count = (uint8_t)count; /* kept for a backup, whatever follows */
    if (get32(image + HEADER_SIZE + count * POINT_SIZE) != crc32(image, (uint16_t)(HEADER_SIZE + count * POINT_SIZE))) {
        table.state = RESPONSE_BAD_CRC;
        return;
    }
    for (uint16_t i = 0; i < count; i++)
        if (!point_valid(i ? &table.points[i - 1] : 0, table.points[i].khz, table.points[i].correction))
            return;
    /* Only now the EEPROM is read, so that without a table the start takes no longer than before. */
    table.state = table.stored_fingerprint == response_fingerprint() ? RESPONSE_ACTIVE : RESPONSE_OTHER_INSTRUMENT;
}

response_state response_status(void)
{
    return table.state == RESPONSE_ACTIVE && !table.enabled ? RESPONSE_OFF : table.state;
}

const char *response_status_text(void)
{
    switch (response_status()) {
    case RESPONSE_ACTIVE: return "ACTIVE";
    case RESPONSE_OFF: return "OFF";
    case RESPONSE_BAD_CRC: return "BAD CRC";
    case RESPONSE_INVALID: return "INVALID";
    case RESPONSE_OTHER_INSTRUMENT: return "OTHER INSTRUMENT";
    default: return "NO TABLE";
    }
}

int16_t response_correction(int32_t freq_10hz)
{
    const point *p = table.points;

    if (response_status() != RESPONSE_ACTIVE || freq_10hz < 0)
        return 0;
    int64_t f = (int64_t)freq_10hz; /* the points in 10 Hz are their kHz times 100 */
    if (f < (int64_t)p[0].khz * 100 || f > (int64_t)p[table.count - 1u].khz * 100)
        return 0;
    for (uint8_t i = 1; i < table.count; i++) {
        int64_t low = (int64_t)p[i - 1].khz * 100, high = (int64_t)p[i].khz * 100;

        if (f > high)
            continue;
        int64_t span = high - low;
        int64_t rise = (int64_t)(p[i].correction - p[i - 1].correction) * (f - low);
        /* Rounded to the nearest 0.01 dB, halves away from zero. */
        int64_t part = (rise >= 0 ? rise + span / 2 : rise - span / 2) / span;
        return (int16_t)(p[i - 1].correction + part);
    }
    return p[table.count - 1u].correction;
}

void response_enable(uint8_t on)
{
    table.enabled = on != 0;
}

uint8_t response_points(void)
{
    return table.count;
}

uint8_t response_point(uint8_t index, uint32_t *khz, int16_t *correction)
{
    if (index >= table.count)
        return 0;
    *khz = table.points[index].khz;
    *correction = table.points[index].correction;
    return 1;
}

uint32_t response_stored_fingerprint(void)
{
    return table.stored_fingerprint;
}

void response_stage_clear(void)
{
    stage.count = 0;
    stage.spoiled = 0;
}

uint8_t response_stage_add(uint32_t khz, int32_t correction)
{
    if (stage.spoiled || stage.count >= RESPONSE_MAX_POINTS
        || !point_valid(stage.count ? &stage.points[stage.count - 1u] : 0, khz, correction)) {
        stage.spoiled = 1;
        return 0;
    }
    stage.points[stage.count].khz = khz;
    stage.points[stage.count].correction = (int16_t)correction;
    stage.count++;
    return 1;
}

uint8_t response_stage_ready(uint8_t count)
{
    return !stage.spoiled && count == stage.count && count >= RESPONSE_MIN_POINTS;
}

uint8_t response_write(uint8_t count)
{
    static uint8_t image[IMAGE_MAX];
    uint16_t length = (uint16_t)IMAGE_SIZE(stage.count);

    if (!response_stage_ready(count))
        return 0;
    for (uint8_t i = 0; i < sizeof magic; i++)
        image[i] = magic[i];
    put16(image + 4, FORMAT_VERSION);
    put16(image + 6, count);
    put32(image + 8, response_fingerprint());
    for (uint8_t i = 0; i < count; i++) {
        uint8_t *p = image + HEADER_SIZE + i * POINT_SIZE;

        put32(p, stage.points[i].khz);
        put16(p + 4, (uint16_t)stage.points[i].correction);
    }
    put32(image + length - CRC_SIZE, crc32(image, (uint16_t)(length - CRC_SIZE)));
    uint8_t written = hal_store_write(image, length);

    response_load(); /* and in use, also after FO0 */
    return written && table.state == RESPONSE_ACTIVE;
}

uint8_t response_erase(void)
{
    uint8_t erased = hal_store_write(0, 0);

    response_load();
    return erased && table.state == RESPONSE_NONE;
}
