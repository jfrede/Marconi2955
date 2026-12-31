# Data formats

## Floating point numbers

Stored numbers use four bytes:

| Byte | Meaning |
|---|---|
| 0 | Exponent, signed |
| 1, 2 | Mantissa, low byte first |
| 3 | Sign: 0 positive, otherwise negative |

```
value = mantissa * 2^exponent
```

## Frequency

Five bytes of BCD (two decimal digits per byte), low digits first, in Hz.

## Settings slot

One slot is 45 bytes.

| Offset | Size | Contents |
|---|---|---|
| 0 | 5 | RF frequency in Hz, BCD |
| 5 | 4 | RF level, float: dBm or volts |
| 9 | 1 | Level unit: 1 V, 2 mV, 3 uV (as entered), 5 dBm |
| 10 | 2 | Level offset, signed, 0.1 dB |
| 12 | 4 | Modulation frequency (RX) or AF generator frequency (TX), float, Hz |
| 16 | 4 | AF level, float |
| 20 | 4 | Modulation level, float |
| 24 | 4 | Level increment |
| 28 | 1 | Level increment kind |
| 29 | 5 | Frequency increment |
| 34 | 1 | Frequency increment kind |
| 35-40 | 6 | Packed flags, see below |
| 41-44 | 4 | Sub-audible tone level, float |

Byte 4 holds the highest digits of the frequency and is never above `10`. Our STORE writes `FF` there
first and the right value last, so a slot with `FF` was never stored or a STORE into it was cut short.
Our RECALL ignores it. The original does not know this mark and takes whatever the slot holds.

Modulation level in the slot:

- FM: kHz divided by 10
- AM: (percent + 1/8) / 39.0625

Increment kinds:

| Kind | Used for | Format |
|---|---|---|
| 1 | RF generator | Level: 16-bit tenths of dB. Frequency: BCD Hz. |
| 2 | Modulation | Float |
| 3 | AF generator | Float |

### Packed flags

| Byte | Bits | Contents |
|---|---|---|
| 35 | 7 | LSB, together with bit 7 of byte 39. Not in the original. |
| | 6 | AC coupling |
| | 5 | Scope shown |
| | 4 | Distortion on |
| | 3-2 | Socket. RX/TX: 0 BNC, 1 N. DUPLEX: 1 two port, 2 one port. |
| | 1-0 | 0 off, 1 SINAD, 2 S/N |
| 36 | 7-4 | Scope timebase |
| | 3-0 | Scope vertical, RX or AM |
| 37 | 7-4 | Scope vertical, FM |
| | 3-0 | Scope vertical, PM |
| 38 | 7-6 | Group: 0 none, 1 modulation, 2 RF, 3 AF |
| | 5-3 | Field: 0 none, 2 level, 4 frequency |
| | 2 | Modulation off |
| 39 | 7 | SSB test: USB, or LSB with bit 7 of byte 35. Not in the original. |
| | 6-5 | Mode: 0 TX, 1 RX, 2 audio test, 3 DUPLEX |
| | 4-3, 2-1 | Modulation kind: 1 AM, 2 FM, 3 PM |
| 40 | 6 | Manual tuning |
| | 5 | Sub-audible tone on |
| | 3 | Repeat sweep (0 means single) |
| | 2-0 | Filter |

## The settings image

The 64 bytes at `EC00`-`EC3F` are the working copy. The first 35 bytes are the same as a slot.
After that, the packed flags are spread out, one value per byte.

The GPIB `SV` command prints this image.

Byte `EC34` holds the sideband of an SSB test: 0 none, 1 USB, 2 LSB. In the original it is a
reserved byte, set to 0 at power-on and never read. In the same way its `RECALL` never reads bit 7
of slot bytes 35 and 39, so slots and images with a sideband are safe in an original.

Our firmware takes the image for `RECALL 00` (and for `STORE FUNCTION` `RECALL` at power-on)
only if it is plausible. Every byte with a fixed range is checked:

- the RF frequency is valid BCD,
- the level unit is 1 to 5,
- both increment kinds are 0 to 3,
- the sign bytes of the level, AF frequency, AF level, modulation level and sub-audible level are `00` or `FF`,
- each spread-out flag byte fits its bit field.

A NOVRAM that was never stored, or lost its contents (all `00` or all `FF`), fails this check.
Images written by the original firmware pass it.

## EEPROM map

| Address | Contents |
|---|---|
| `F000` | Settings slots. Slot n starts at `F000 + (n - 1) * 45`. |
| `F681`, `F685`, `F689` | Three constants of 4 bytes for the RF directional power head. Not used by our firmware. |
| `F697`-`F69B` | Tone decoder of the original, one value for each tone standard. Not used by our firmware. |
| `F69C` | Power meter correction, low bands |
| `F6B8` | Non-zero: voltages shown as EMF, otherwise PD |
| `F6B9` | Non-zero: RF counter resolves 1 Hz, otherwise 10 Hz |
| `F6BA` | Bit 0 set: S/N is the default, otherwise SINAD |
| `F6BB` | Non-zero: STORE and GPIB memory writes are blocked |
| `F6BF` | Extra power meter correction |
| `F6DD`, `F6DE` | Options of the tone functions in the original. Not used by our firmware. |
| `F6DF` | Non-zero: the PD/EMF choice is not offered |
| `F700` | Level table offset for each 10 dB step |
| `F70C` | DAC trim for each dB |
| `F717` | AM tracking |
| `F723`, `F74A`, `F77A` | FM tracking, by frequency range |
| `F68D`-`F68E` | External attenuator at the N socket, 0.1 dB, low byte first. Our firmware only. |
| `F68F`-`F690` | The same for the BNC socket |
| `F691`-`F692` | AF generator attenuator, 1 to 300 in 0.1 dB, low byte first. Our firmware only; counts only while `F7A8` is non-zero. Any other value but 0 means off. |
| `F693` | 1: power-on recalls the last session (`STORE FUNCTION` set to `RECALL`), only while `F6BB` is 0. Our firmware only. |
| `F694` | Pad of the N socket as measured, 170 to 230 in 0.1 dB, for the RF generator. Our firmware only. Any other value means 20 dB. |
| `F6BC`-`F6BE` | Last self test failure code of each test group (1, 2, 3) |
| `F6E0`-`F6FD` | User-defined tones, 15 words: 0.1 Hz, or bit 15 set and whole Hz from 3276.8 Hz |
| `F6FE`-`F6FF` | User-defined tone duration, 0.1 ms |
| `F7A7` | Option of the original that acts in DUPLEX. Not used by our firmware. |
| `F7A8` | Non-zero: AF generator attenuator fitted. The original assumes 20 dB; ours takes `F691`, or 20 dB if that is 0. |
| `F7A9` | Non-zero: 600 ohm dBm accessory fitted |
| `F7AA` | Power meter correction, high bands |

Wait 10 ms after each EEPROM write. Our firmware writes only the bytes that change, also for STORE and
`PO`/`DU`, and waits only after those.

These values belong to one particular instrument. Back them up before experimenting.

## Frequency response table (RP2350 board)

Not in the original. The last 4 KB sector of the board's 2 MB flash, `0x1FF000` to `0x1FFFFF`
(`0x101FF000` in the address map), holds the frequency response table of the RF generator
([gpib.md](gpib.md)). The linker keeps the firmware out of this sector, and `picotool load` erases only
the sectors that the new firmware covers, so the table stays when the firmware is updated. All numbers
are little endian.

| Offset | Size | Contents |
|---|---|---|
| 0 | 4 | Magic, the characters `FRSP` |
| 4 | 2 | Format version, 1 |
| 6 | 2 | Number of points n, 2 to 64 |
| 8 | 4 | Fingerprint of the instrument it was written in |
| 12 | 6 n | Points: frequency in kHz (4 bytes), correction in 0.01 dB (2 bytes, signed, positive raises the level) |
| 12 + 6 n | 4 | CRC-32 of all bytes before it |

The rest of the sector is erased (`FF`). An erased sector, or one without the magic, is no table.

- The points have rising frequencies from 1 kHz to 2 GHz and corrections from -20 dB to +20 dB.
- The CRC-32 is the usual one (reflected, polynomial `EDB88320`, start and final XOR `FFFFFFFF`, as in zlib).
- The fingerprint is the same CRC-32 over the EEPROM bytes from `F717` to `F7FF`, in order of their
  address, without the user's own bytes in that range (`F7A8`-`F7A9`, the accessories). These are the
  tracking and power meter calibration data, which the level calibration (`F700`-`F716`) does not change.
  A table is used only if the fingerprint matches the instrument's at power-on.
