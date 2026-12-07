#include "ham.h"

#include "format.h"

/* A frequency in kHz, as 10 Hz units. */
#define KHZ(khz) ((uint32_t)((khz) * 100.0 + 0.5))

typedef struct {
    const char *name; /* the character set has no lower case c, so all in capitals */
    uint32_t low, high;
} ham_band;

/*
 * The bands the FREQ step keys go through, to the middle of each. Edit as needed; the order
 * does not matter. Limits as in Germany (AFuV, class A). The generator starts at 0.4 MHz and
 * the transmitter test tunes from 1.39 MHz, so the list starts with 160 m.
 */
static const ham_band bands[] = {
    {"160M", KHZ(1810), KHZ(2000)},
    {"80M", KHZ(3500), KHZ(3800)},
    {"60M", KHZ(5351.5), KHZ(5366.5)},
    {"40M", KHZ(7000), KHZ(7200)},
    {"30M", KHZ(10100), KHZ(10150)},
    {"20M", KHZ(14000), KHZ(14350)},
    {"17M", KHZ(18068), KHZ(18168)},
    {"15M", KHZ(21000), KHZ(21450)},
    {"12M", KHZ(24890), KHZ(24990)},
    {"10M", KHZ(28000), KHZ(29700)},
    {"6M", KHZ(50030), KHZ(51000)},
    {"4M", KHZ(70150), KHZ(70200)},
    {"2M", KHZ(144000), KHZ(146000)},
    {"70CM", KHZ(430000), KHZ(440000)},
};

#define BAND_COUNT (sizeof bands / sizeof bands[0])

/* S9 as IARU Region 1 Technical Recommendation R.1 sets it, into 50 ohms. */
#define S9_HF (-730)           /* 50 uV, below 30 MHz */
#define S9_VHF (-930)          /* 5 uV, from 30 MHz */
#define VHF_FROM KHZ(30000)
#define S_UNIT 60              /* 6 dB */
#define S_UNITS_BELOW_S9 9
#define OVER_S9_STEP 100       /* 10 dB */
#define OVER_S9_STEPS 6        /* up to S9+60 dB */

uint32_t ham_band_step(uint32_t freq, int8_t direction, uint32_t min, uint32_t max)
{
    uint32_t best = 0;

    for (uint32_t i = 0; i < BAND_COUNT; i++) {
        uint32_t middle = (bands[i].low + bands[i].high) / 2u;

        if (middle < min || middle > max || (direction > 0 ? middle <= freq : middle >= freq))
            continue;
        if (!best || (direction > 0 ? middle < best : middle > best))
            best = middle;
    }
    return best;
}

const char *ham_band_name(uint32_t freq)
{
    for (uint32_t i = 0; i < BAND_COUNT; i++)
        if (freq >= bands[i].low && freq <= bands[i].high)
            return bands[i].name;
    return 0;
}

int16_t ham_s9(uint32_t freq)
{
    return freq < VHF_FROM ? S9_HF : S9_VHF;
}

/* The S steps from S0 upwards. */
static int16_t s_step(int16_t s9, uint8_t index)
{
    if (index <= S_UNITS_BELOW_S9)
        return (int16_t)(s9 - (S_UNITS_BELOW_S9 - index) * S_UNIT);
    return (int16_t)(s9 + (index - S_UNITS_BELOW_S9) * OVER_S9_STEP);
}

uint8_t ham_s_step(int16_t level, int16_t s9, int8_t direction, int16_t *step)
{
    const uint8_t count = S_UNITS_BELOW_S9 + 1 + OVER_S9_STEPS;

    if (direction > 0) {
        for (uint8_t i = 0; i < count; i++) {
            if (s_step(s9, i) > level) {
                *step = s_step(s9, i);
                return 1;
            }
        }
    } else {
        for (uint8_t i = count; i-- > 0;) {
            if (s_step(s9, i) < level) {
                *step = s_step(s9, i);
                return 1;
            }
        }
    }
    return 0;
}

/* A difference in 0.1 dB, whole decibels without a decimal. */
static char *put_db(char *out, char sign, int16_t tenths)
{
    *out++ = sign;
    out = tenths % 10 ? put_fixed(out, (uint32_t)tenths, 1) : put_fixed(out, (uint32_t)(tenths / 10), 0);
    return put_text(out, "dB");
}

void ham_format_s(char *out, int16_t level, int16_t s9)
{
    int16_t s0 = (int16_t)(s9 - S_UNITS_BELOW_S9 * S_UNIT);

    *out++ = 'S';
    if (level >= s9) {
        *out++ = '9';
        *out = 0;
        if (level > s9)
            put_db(out, '+', (int16_t)(level - s9));
    } else if (level < s0) {
        *out++ = '0';
        put_db(out, '-', (int16_t)(s0 - level));
    } else {
        int16_t above = (int16_t)(level - s0);

        *out++ = (char)('0' + above / S_UNIT);
        *out = 0;
        if (above % S_UNIT)
            put_db(out, '+', (int16_t)(above % S_UNIT));
    }
}
