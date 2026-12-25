# Hardware specification

This is the hardware as the firmware sees it. Addresses are hexadecimal.

Most of this was worked out from the service manual and from watching the original firmware.
Where we only inferred a meaning, the text says so.

## Overview

- CPU: Intel 8085A with a 5 MHz crystal, which gives a 2.5 MHz clock (0.4 us per T-state). All
  peripherals are memory-mapped.
- Screen: 40 columns by 32 rows of characters.
- Keyboard: 8 by 8 matrix.
- Knob: the VARIABLE control, which gives steps and a direction.

## Memory map

| Address | Contents |
|---|---|
| `0000`-`DFFF` | Program ROM, 56 KB |
| `E000`-`E7FF` | Peripherals on other boards |
| `E800`-`EFFF` | Peripherals on the processor board |
| `EC00`-`EC3F` | NOVRAM: current settings (64 bytes) |
| `F000`-`F7FF` | EEPROM (X2816, 2 KB): stored settings and calibration |
| `F800`-`FFFF` | RAM, 2 KB |

## Interrupts

| Interrupt | Source |
|---|---|
| RST 5.5 | GPIB |
| RST 6.5 | Key pressed |
| RST 7.5 | VARIABLE knob step. The SID pin gives the direction. Also used as a timer for tones. |

## RF generator and output level

| Register | Direction | Use |
|---|---|---|
| `E000` | write | Synthesizer band and divider |
| `E001` | write | Digits for the synthesizer, see below. Bit 7 is one attenuator step. |
| `E016` | write | Routing: low bits follow the RF band; AM, FM (bit 3) or PM (bit 2); transmit bit; AF generator range |
| `E017` | write | Coarse attenuator (bits 7-5), socket changeover (bit 4, see below), power range (bit 3), strobe of the audio clock PLL (bit 2), range of the audio frequency count (bits 1-0) |
| `E018` | write | Modulation tracking DAC |
| `E019` | write | IF correction DAC |
| `E01A` | write | Fine level DAC low bits (bits 7-6), output mode (low nibble) |
| `E01B` | write | Fine level DAC high bits |

Output mode in `E01A`: 4 means FM, 3 means AM, 7 means modulation off.

`E017` bit 4 swaps the two RF sockets. Set: the generator drives the BNC socket, and the N
socket feeds the measuring receiver, power meter and RF counter. Clear: the other way round.
So the receiver test sets it for the BNC socket and the transmitter test sets it for the N
socket. (Inferred: both firmwares do this, and the socket LEDs follow.)

### Loading the synthesizer

The synthesizer has two dividers (HEF4751V), one for the coarse and one for the fine digits. Each
takes its seven digits from a FIFO (40105), which the firmware fills through `E001`:

| Bit | Use |
|---|---|
| 7 | One attenuator step. Not part of the synthesizer, so keep it. |
| 6 | Low: the dividers read their digits |
| 5 | Low: shifts the digit into the FIFO of the fine divider |
| 4 | Low: shifts the digit into the FIFO of the coarse divider |
| 3-0 | Digit |

Reading works with the 5 kHz reference, so the length of the low pulse on bit 6 matters:

- Shorter than one period (200 us), and it can fall between two edges. The dividers then read
  nothing and the FIFOs fill up.
- Longer than 1.4 ms, and a second reading starts, which finds too few digits. From then on every
  frequency is wrong, because the digits are out of step.

After reading, the last digit stays at the output of the FIFO. So there must always be one digit
more than the dividers take, and it has to be put there once after switching on: hold bit 6 low for
10 ms to empty the FIFOs, shift eight digits into each instead of seven (1 for the coarse divider,
10 for the fine one, the digits that end every frequency), and give one reading pulse. Without this,
or after a pulse that was too long, every frequency is off by a digit. The same sequence puts it
right again, so our firmware also runs it on a device clear and after `PO`, `DU` or a menu wrote to
`E001`. The frequency is undefined meanwhile, so the level should be set before.

## Audio generator and modulation

| Register | Direction | Use |
|---|---|---|
| `E010`, `E011` | write | Audio frequency count, low and high byte |
| `E012` | write | Variable oscillator level DAC |
| `E013` | write | Fixed 1 kHz source level, for modulation |
| `E014` | write | Fixed 1 kHz source level, for the AF generator output |
| `E015` | write | Audio filter band and level range |

The clock of the audio generator (6.5536 MHz) comes from a PLL that must be programmed once after
switching on. It shares `E010`: write a word there, then set bit 2 of `E017` and clear it again. The
high nibble of a word is the register, the low nibble the data, as in an MC145145. The divider is
2048 (registers 0 to 3) and the reference divider 3125 (registers 4 to 6), so the words are `00`,
`10`, `28`, `30`, `45`, `53` and `6C`, and 10 MHz / 3125 x 2048 gives the clock. Write the audio
frequency again afterwards.

Bits 1-0 of `E017` go with the count, seen in the writes of the original firmware:

| Audio frequency | Bits 1-0 | One count |
|---|---|---|
| Below 3276.8 Hz | 3 | 0.1 Hz |
| Up to 10 kHz | 2 | 1 Hz |
| Above 10 kHz | 0 | 1 Hz |

The rest of `E017` sets the RF level and the sockets, so both uses must keep those bits as they are.
`E014` holds anything after switching on, and with it the level at AF GEN OUTPUT.

## Measurement switching

| Register | Bits | Use |
|---|---|---|
| `E03B` | 7-6 | Power meter range |
| | 3-2 | Audio filter: `01` band pass, `00` low pass (wide), `10` 300 Hz. Toggling bit 3 at audio rate makes the warning tone. |
| | 1-0 | Demodulator: `00` AM, `10` FM, `01` PM |
| `E03D` | 7-6 | Source of the scope and the audio counter: `01` AF INPUT (receiver test), `10` the signal behind the audio filters (transmitter measurements) |
| | 5-4 | Scope and trigger gain |
| | 3-2 | Voltmeter range |
| | 1-0 | Path: `00` volts or peak, `01` through the notch filter, `10` power |
| `E03E` | 7, 1 | Voltmeter range |
| | 6, 3, 1 | Scope and trigger gain |
| | 5-4 | Source of the audio filters and the voltmeter: `10` AF INPUT, `01` the demodulated signal |
| | 2 | AC coupling |
| | 0 | Peak hold: the peak detectors are switched off and keep their value while the voltmeter measures power |

The range and gain patterns are in the tables at the top of `fw/meter.c`. Bit 1 of `E03E` belongs to
both: each change of the voltmeter's range that moves it also steps the trigger gain, and the audio
counter then measures one false period. The loudspeaker is behind the gains of bits 7 and 1, 20 dB each,
and in front of the notch filter. Bits 3-2 of `E03D` are the stage between the two (`11`, `10`, `01`, `00` for
a factor of 1, 2, 5 and 10 in volts).

A change of the source with bits 5-4 of `E03E` gives a jump behind the filters that lasts 10 to 20 ms, measured
on one instrument. Peak detectors that are on at that moment hold it, and fall with a time constant of 0.89 s.

## ADC

An ADC0809 with four inputs. Writing to an address starts a conversion on that input.
Reading returns the result of the last conversion.

A conversion takes 0.3 ms, and no status bit shows its end. A read before that returns the old
result, which often belongs to another input. Starting a conversion breaks off the one that is
running. The input must not be switched to another path during that time either.

| Address | Input |
|---|---|
| `E800` | Positive peak |
| `E801` | Negative peak |
| `E802` | RMS voltage, or power, depending on the path selected |
| `E803` | Horizontal shift |

## Status and control register `EE00`

Reading:

| Bit | Meaning |
|---|---|
| 7 | Screen can be written. Follows the line sync of the screen, one line is 64 us. |
| 4-3 | Range chosen by the hardware for the audio counter: `00` one period with 500 kHz, `01` one period with 5 MHz, `11` ten periods with 5 MHz. Ten periods above about 900 Hz, with a small hysteresis, measured on the instrument (880 Hz and below always single periods, 930 Hz and above ten; 885 Hz after a higher tone either); the manual says about 1.2 kHz and 800 Hz. Timers measure each period and latches change the range at the next edge, so after a pause the first count of ten periods is only a part of them (sometimes a short part out of range first, then another). After a tone one more count comes 3 to 9 ms after the last, mostly a period far too long. The range may then go to `00`: the counter at 500 kHz runs over only after 131 ms, so a shorter pause shows no "no edges", and the first count after it is the time since that last count (47527 after 94 ms). At a large step down (2400 Hz to 885 Hz) an edge of its own sometimes splits one count in two parts whose sum is the count: 3363.2 and 1476.3 Hz for the mix, 4441.7 and 1106.0 Hz for the next tone; the firmware may miss the short part (983.9 Hz for 885 Hz). Rarely the trigger misses an edge or two at a step, so that the count is too long (920.8 Hz at 1124 Hz to 1197 Hz). |
| 2 | Analog circuits have settled. Goes to 0 with every access to `E030`-`E03F` and back to 1 65 ms after the last one. It does not say that an ADC conversion is finished. |
| 0 | RF overload: BNC input tripped or the N socket pad is too hot. One input for both. |

Writing (other functions share this register, so keep a copy; the default is `3D`):

| Bit | Meaning |
|---|---|
| 1 | Stops the scope timebase while it is reprogrammed |
| 0 | Enables the RF counter gate |
| 2 | A low pulse recalls the NOVRAM's stored copy (inferred from behaviour) |

## Counters

An AMD Am9513 timer chip: data at `EA00`, command at `EA01`.

| Counter | Use |
|---|---|
| 2 | Gate time of the RF counter |
| 3 | Period of the audio signal |
| 5 | Scope timebase |

Counter 2 is a one-shot: a start command opens the gate after 0.2 to 0.3 ms and closes it when the
gate time is over. Bit 2 of the status (read `EA01`) is 0 while the gate is open and 1 when it is
done. Two traps:

- Right after the start the bit still says "done" from the time before.
- Never start the counter again while it runs. The command resets the logic that chooses its reload
  register, and the gate can stay open for ever. Disarm it, load it twice and set its output to 1 to
  get out of this: commands `C2`, `42`, `42`, `EA`.

RF counter registers:

| Register | Use |
|---|---|
| `E004` | Read one decimal digit (low nibble) |
| `E005` | Digit number in the high nibble. Digit `F` clears the counter. Also receiver tuning data. |
| `E006` | Bit 0 tuning strobe, bit 1 low band, bit 2 fine resolution, bit 3 power range, bit 4 run. While bit 4 is set, the counter does not see `E005`: clear it before the clear pulse and before reading digits. |

## Timing

On the 8085 at least a few microseconds pass between two accesses without any effort, and many
waiting times are hidden in slow code. A faster processor has to wait on purpose. The second column
is what the original firmware leaves, from traces in the emulator, the last what the hardware needs.
Where no data sheet gives that, the firmware waits as long as the original: what one instrument puts up
with says nothing about another one.

| What | Original | Needed |
|---|---|---|
| ADC: start a conversion, then read it or switch the path | 1.5 ms or more | 0.3 ms (ADC0809 at 250 kHz). Ours takes 0.5 ms |
| Analog circuits after a change of path, range or filter | waits for `EE00` bit 2 | 65 ms |
| RF counter: start, then look at "gate done" | 10 ms or more | 0.3 ms |
| RF counter: select a digit, then read it | 83 us | not known, a custom chip without a data sheet; 3.4 us worked on one instrument. Ours takes 83 us too |
| RF counter: clear pulse | 84 us | not known, as above. Ours takes 83 us |
| Am9513: between two writes | | 1 us |
| Synthesizer: digit before its shift pulse, shift pulse | 13 us, 78 us | pulse of 75 us (service manual) |
| Synthesizer: reading pulse | 500 us | more than 200 us, less than 1.4 ms |
| Synthesizer: from one reading pulse to the next | 1.8 ms | 1.7 ms |
| Receiver oscillator: strobe | 106 us | 30 ns (MC145145); not known for the lines into the RF box. Ours takes 106 us too |
| Key: from a change of the columns to reading the rows | about 7 us | not known; a row pulled down through a contact falls slowly. The scan waits 5 us on top of the bus cycle (`KEYS_SETTLE_US`) |
| Key: contact must stay the same | 40 ms | 2 ms to count, open for less than 2 ms on the way allowed, then none counts until 30 ms without a key (`keys.h`); 40 ms at power-on |
| AF counter: how often it is read | 39 ms (RX), 207 ms (TX) | 10 ms; the reading averages 250 ms, "no signal" after 0.5 s (`afcounter.c`) |
| TONES: how often the counter is read | | 1 ms (`tones.c`) |

## Screen

| Register | Use |
|---|---|
| `E025` | Write a character at the current position |
| `E026` | Column, 0-39 |
| `E027` | Row, 0-31 |

Wait for `EE00` bit 7 to rise and fall, then write row, column and character at once, with interrupts
off: a character written later can land at another place. The screen memory cannot be read back.

The scope trace does **not** go through the CPU. It comes from the analog board directly into
the video signal. The firmware only draws the grid and the labels.

### Useful character codes

The character generator is a separate PROM. The codes we use:

| Code | Character |
|---|---|
| `23` | Underline |
| `22`, `24`, `27`, `28`, `29` | Lower-case z, micro, m, d, k |
| `3C`, `40`, `5B` | Box: top left, horizontal, top right |
| `3F`, `5D` | Box: left side, right tip |
| `3E`, `5C` | Box: bottom left, bottom right |
| `3B` | Top edge of reverse-field text, placed in the row above |
| `DC` | Entry cursor |
| `E0`-`EF` | Pieces of a bar chart |
| `F0`-`FF` | The same pieces, mirrored |

Reverse-field text:

| Normal | Reverse code |
|---|---|
| `A`-`Z` | Character code plus 32 |
| `0`-`9` | 3 to 12 |
| `.` | 1 |
| `-` | 0 |

## Keyboard

Write to `E023` to drive the columns. Read the rows from `E022` (active low).

The key code is `row * 8 + col + 1`.

| Row | Col 0 | Col 1 | Col 2 | Col 3 | Col 4 | Col 5 | Col 6 | Col 7 |
|---|---|---|---|---|---|---|---|---|
| 0 | TX | AF GEN | FREQ | 1 | 9 | MHz/V | 300 Hz | |
| 1 | SCOPE | SINAD S/N | | 2 | 0 | Hz/uV | SELECT | |
| 2 | HELP | AC/DC | LOW PASS | 3 | DEL | dBm | FREQ down | LEVEL down |
| 3 | TONES | SET MOD | STORE | 4 | | kHz/mV | VERT expand | HORIZ expand |
| 4 | BAR CHART | MOD ON/OFF | RECALL | 5 | . | PM | VERT compress | HORIZ compress |
| 5 | HOLD | DIST'N | BAND PASS | 6 | - | dB | FREQ up | LEVEL up |
| 6 | RX | RX=TX FREQ | LEVEL | 7 | | FM | | |
| 7 | DUPLEX | RF GEN | INCR | 8 | | AM% | REP | SINGLE |

The firmware treats row 0, column 6 as a direct 300 Hz filter key. We do not know of a
front panel key for it.

The eight keys in column 0 sit beside the screen. Menus use them as soft keys.

## Front panel LEDs

`E024` latches the LEDs beside the modulation keys and the RF sockets. A 1 lights the LED.

| Bit | LED |
|---|---|
| 7 | AM |
| 6 | PM |
| 5 | FM |
| 4 | N socket |
| 3 | BNC socket |
| 2-0 | Not known. The original never sets them on purpose. |

The original writes the LEDs in this order:

1. Disable interrupts.
2. Write the LED byte to `E023`, then the same byte to `E024`.
3. Write the keyboard column value back to `E023`.
4. Pulse `EE00` bit 5 low. This clears the key-pressed latch that step 2 may have set.
5. Enable interrupts.

The LED latch may take its data from the column lines rather than from the data bus. We have
not checked this in the circuit diagram, so keep the whole sequence.

The original keeps a copy of the LED byte. It changes either the modulation bits or the socket
bits and leaves the others as they are.

What the original shows:

| Situation | LEDs |
|---|---|
| Power on, self test | All five on |
| TX | The TX modulation kind: AM, FM or PM |
| RX | The RX modulation kind: AM or FM |
| AUDIO TEST | Modulation LEDs off. The socket LEDs stay as they were. |
| DUPLEX | Both modulation kinds. They are normally the same, so one LED is on. |
| RX, TX: BNC or N selected | That socket |
| DUPLEX two port | Both sockets |
| DUPLEX one port | N |
| HELP, TONES, HOLD DISPLAY, MOD ON/OFF | No change |

In the original, TX and RX each keep their own socket selection, so the socket LED can change with
the mode. In our firmware they share one, and AUDIO TEST shows it too.

## GPIB

A NEC uPD7210 at `E048`-`E04F`. The address switches read from `E040`, inverted.

| Register | Read | Write |
|---|---|---|
| `E048` | Data in | Data out |
| `E049`, `E04A` | Interrupt status 1, 2 | Interrupt masks |
| `E04B` | Serial poll status | Serial poll mode |
| `E04C` | Address status | Address mode |
| `E04D` | | Auxiliary commands |
| `E04E` | | Address |
| `E04F` | | End-of-string byte |

The chip asks for a data byte (status 1, bit 1) when it may send, and again after it has sent the
last byte of an answer. That last request must be dropped when the instrument is no longer the
talker. Otherwise the first byte of the next answer is written while the controller still sends
commands, and it never reaches the bus.

Status 1, bit 2 says that a byte was lost. With several answers waiting, that happens after the end of
each: the controller stops listening before it takes the talk address away, and the chip lets go of a
byte it gets in between. As in the original, the firmware sends that byte again, except for LF and ETX.

The GPIB interface is an option. The firmware checks whether the chip answers.

## Non-volatile memory

The NOVRAM holds the current settings. Its hardware saves a copy by itself when power fails.
The firmware only has to keep `EC00`-`EC3F` up to date.
