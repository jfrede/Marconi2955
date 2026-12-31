# Principles of operation

How each function of the 2955 works, as far as the firmware is concerned.
Register details are in [hardware-spec.md](hardware-spec.md).

## The instrument in one paragraph

The 2955 tests two-way radios. It has an RF generator with modulation (to test a receiver),
an RF power meter, frequency counter and demodulator (to test a transmitter), and an audio
generator and voltmeter. The firmware mostly sets switches and DACs, reads an ADC and counters,
does some maths and writes text to the screen.

There are four operating modes: receiver test (RX), transmitter test (TX), DUPLEX (both at once)
and audio test.

## RF generator frequency

The synthesizer works at a higher frequency than the output. Dividers and mixers bring it down.
A table in `synth.c` gives each frequency band a band code, an offset and a multiplier:

```
synthesizer frequency = offset + output frequency * multiplier
```

The result is sent as two blocks of seven decimal digits over a simple serial interface.

The output has steps of 50 Hz, and of 100 Hz from 530 MHz on. Any other frequency, whether typed, recalled
or reached in steps, becomes the nearest of these, and the screen shows that one. What the rounding
leaves over goes into the next step, so that steps of 6.25 kHz add up exactly.

FM deviation depends on the synthesizer frequency, so the tracking DAC is corrected from
EEPROM tables. For AM, a different table is used, and it depends on the output level.

## RF output level

The level is set in two parts:

1. **Coarse:** a switched attenuator in 10 dB steps.
2. **Fine:** a 10-bit DAC covers the part inside one 10 dB step.

```
attenuation = -level - socket loss
```

The socket loss is 0 dB on BNC and 20 dB on N, which has a 20 dB pad. An external attenuator of
0 to 40 dB can be added for each socket. The firmware keeps the total as one value per socket
(`level_socket_loss`), so the shown level is always the level at the connected equipment.

The pad of the N socket is not exactly 20 dB, and relays and cables add to it. Its real value can be
stored in the EEPROM (`F694`, see [data-formats.md](data-formats.md)). The generator then makes up for the
difference at the N socket, also in one-port DUPLEX, where the splitter sits behind the same pad. So one
level calibration fits both sockets. The power meter does not use the value, because its own calibration
contains the pad. The level range stays the same: with a pad of 20.5 dB, all levels from -20.5 to -20 dBm
at the N socket give -20.5 dBm. The value acts from the next level change on.

The tens of dB choose the attenuator step. The remainder is an index into the level table,
which gives the DAC value. EEPROM values correct the table for each instrument. The table was
measured with a spectrum analyser by stepping the DAC at one attenuator setting. The curve has
the same shape from 30 to 800 MHz within 0.4 dB. Its absolute position is the one of the original
firmware, because the EEPROM values belong to that: with the same values both give the same level
within 0.2 dB.

The step in use has some hysteresis: when the attenuation moves into the first dB of the next
step up (for example from 39.9 to 40.0 or 40.5 dB), the step in use stays and the DAC goes to
10.0 to 10.9 dB of it. The table reaches that far. A typed level always takes its own step.

Voltage entries are converted:

```
dBm = 20 * log10(V / 0.2236)         0.2236 V is 0 dBm into 50 ohms
```

If the level is shown as EMF rather than PD, subtract 6.02 dB. The EMF is twice the voltage
across a matched load.

A change between PD and EMF keeps the number of a level in volts, so the level itself moves by
6 dB. It goes out when HELP closes, or at once with the GPIB commands `PD` and `EM`. Where the
generator is parked (transmitter and audio test) it waits for the receiver test, and the level of
DUPLEX waits for DUPLEX. A level that is then outside its range moves by 20 dB, as in the original.

The knob and the step keys add to an offset in dB. A value entered in volts stays in volts.

### Switching the attenuator

The four pads are 40, 40 and 20 dB in the attenuator register and 10 dB on a bit of the
synthesizer register; the socket switch shares the attenuator register. Not every instrument
has the same attenuator, and some have been modified, so the waits suit the slowest one: those of
the original firmware, and longer ones before anything raises the level. The firmware splits each
change into what lowers the level and what raises it:

1. Lower: pads in, 35 ms if a 40 or 20 dB pad went in, then a smaller DAC value.
2. Move the socket switch, if it changes, and wait 7 ms.
3. Raise: pads out, then a larger DAC value.
4. If any pad switched, wait another 35 ms.

Pads switch one at a time, from the first 40 dB pad down to the 10 dB pad, each followed by about
1.4 ms. In this order neither socket gets more than the higher of the old and the new level, as
long as the pads follow within those waits.

The attenuator the instrument was built with has latching push-pull actuators for the 40 and 20 dB
pads. Measured on one of them at 145.5 MHz, the 20 dB pad is in 10 to 17 ms after the write and the
first 40 dB pad after 12 to 24 ms. The longest times came in the first switchings after a long rest.
They are out after at most 8 and 15 ms. The 35 ms are what the original firmware waits after the
whole change. Without them, pads that take longer than about 4 ms
let the output pass up to 19 dB above both levels for the rest of their time (calculated). A
solid-state attenuator, whose pads switch at once, does not need them.

The 10 dB pad gets 7 ms when it goes in, because it is a relay, as the socket switch is. Such a relay
(Teledyne 172) may take 6 ms to operate. Measured on one instrument, the level falls about 1.9 ms
after the write to the 10 dB pad, and the contacts are quiet after up to 2.9 ms. With 1.4 ms and a
solid-state attenuator, whose pads switch at once, a step from -20 to -19 dBm at the BNC socket gave
about 10 dB too much for 0.5 ms.

At power-on the DAC goes to zero, the 40 and 20 dB pads go out for about 20 ms, and then all pads
are in before the first level is set. The original does this too, probably to bring the latching
actuators into a known state, but leaves the DAC as it was. It also does it on a device clear. Ours does not, because the DAC
alone takes off only about 33 dB, so the output would pass far above both levels.

A change starts from what the registers hold, which the register menu, the calibration data menu
and the GPIB command `PO` can write too. When one of these menus is left, the level is set again.

In the transmitter and audio tests the generator is parked at 100 dB of attenuation, whatever
the receiver test had. `SELECT` in the transmitter test changes only the socket switch.

Both tests share the choice of the socket, the one the equipment is connected to. The switch itself
moves with the test, because bit 4 of `E017` says where the generator goes: the receiver test sends it to
the chosen socket, the transmitter test to the other one. If `SELECT` changed the socket in the
transmitter test, the receiver test checks its level against the limits of the new socket before
the generator leaves its parking level.

## Modulation of the RF generator

An audio source drives the modulator. There are two sources:

- a fixed 1 kHz tone
- a variable oscillator, whose frequency is a count sent to the hardware

A DAC sets the modulation level. Each has two ranges, for better resolution:

| Modulation | Low range | High range |
|---|---|---|
| FM | 25 Hz per count, below 6.375 kHz | 100 Hz per count |
| PM | 0.025 rad per count, below 6.375 rad | 0.1 rad per count |
| AM | below 25 %, four times finer | 25 % and above |

PM uses the FM modulator with a pre-emphasis network in front of it, selected by bit 2 of `E016`
instead of bit 3. The DAC count is that of FM, with 1 rad counting as 1 kHz. At a modulation
frequency of 1 kHz, PM and FM with the same number give the same signal. The limit is the same
too: below 25.5. The original also stores the PM level in the format of the FM deviation.

## AF voltmeter

The audio input goes through range switches to an RMS detector and the ADC.

```
volts = ADC reading * volts per count for the range
```

There are ten ranges, from 0.5 mV to 0.5 V per count. If the ADC reaches full scale (255), the
firmware moves up a range. If the reading is small, it moves down. The thresholds are different
in each direction, so the range does not flip back and forth.

After changing a switch, wait for the "settled" bit before trusting the next reading. The bit says
nothing about the ADC. A conversion takes 0.3 ms, and until it is over a read gives the result of
the one before, often of another input. So both measuring cycles do nothing at all, not even
switch a path, until the conversion they started has had its time (`adc.c`).

When a test starts, or the second reading changes, the result at hand can come from the notch path or
from another test. The firmware drops it and begins with a conversion of its own. The readings
follow after about 0.13 s, and their places stay empty until then.

## SINAD, S/N and distortion

There is a notch filter fixed at 1 kHz. The firmware measures the signal, then the signal through
the notch. What the notch leaves is noise and distortion.

The notch path has 20 dB of extra gain.

```
SINAD      = 20 dB - 20 * log10(notch volts / total volts)
distortion = notch volts / total volts * 10 %
S/N        = 20 * log10(total volts / noise volts)
```

For S/N, the firmware switches the modulation off for 200 ms and then measures what is left.

Because the notch is fixed, these readings only make sense with a 1 kHz tone.

Readings are smoothed by two simple low-pass filters in a row.

Without audio both voltages are a count or two of the ADC, and their ratio is 20 to 26 dB. The display
then says `NO SIGNAL`: when the audio counter has seen no edge for half a second, or below 2 mV behind
the filter. This is not in the original. Only the voltage counts for S/N, which switches the
modulation off itself, and with the scope on, whose scale sets the sensitivity of the counter. The sensitivity search takes such a reading as 0 dB, so a
receiver whose squelch closes gets more level.

### Receiver sensitivity search

This is not in the original. In the receiver test, `SINAD S/N` first marks the reading in
reverse field; further presses switch between SINAD and S/N, and the mark stays. A target typed
then appears over the reading, and `dB` starts the search for the generator level that gives
it, from 1 to 40 dB. Any key or a turn of the knob stops the search and closes its box; the
level stays where it is. Over GPIB the key switches at once, as in the original, because the
`SN` command relies on that; `SN12` starts a search for 12 dB.

The generator goes to S9 (-73 dBm below 30 MHz, -93 dBm from there). A box between the bar
charts says what has to be put right before the search can start:

| Message | Condition |
|---|---|
| `INCR AF LEVEL`, `DECR AF LEVEL` | AF VOLTS not within 0.1 V to 3 V: the receiver's volume |
| `FREQ NOT 1kHz` | SINAD only: the tone not within 1 kHz ± 100 Hz, the notch frequency |
| `S9 SINAD LOW`, `S9 S/N LOW` | The reading at S9 not above the target |
| `MOD IS OFF` | No SINAD or S/N without modulation |

Once all is right, the search starts by itself. It averages three readings at a time and moves
the level by the error divided by the slope of the reading against the level (0.8 of that step,
at most 20 dB). The slope is learnt from two such steps at least 3 dB apart, between 0.5 and 4.
Within 3 dB of the target it averages eight readings, and the step falls with each further
step: 0.8, 0.4, 0.27 and so on of the full step. Two steps in a row below 0.2 dB end the search.
After each level change it waits 300 ms and two readings, for the receiver and a measurement
that was already running.

The result is shown first in the unit GEN LEVEL was typed in (a voltage, PD or EMF as the
parameter says, or dBm), then in the other. If the level range ends before the target, or the
reading does not come within 3 dB after 15 steps, the box says `NOT FOUND`.

S/N is (signal + noise) / noise, the measure of data sheets that quote 10 dB S+N/N for AM.
For SSB it does not work: the tone is the carrier itself, offset by 1 kHz, and switching the
modulation off does not take it away. With an offset carrier, AM at 0 % and SINAD as the target,
SINAD is close to S+N/N as long as distortion is small. The AM key sets this up: pressed again
it gives USB, and once more LSB, with the generator 1 kHz above or below GEN FREQ. The generator
stays within its range, so USB ends at 999.999 MHz and LSB starts at 0.401 MHz.

## Audio frequency counter

The counter measures the **period** of the audio signal against a known clock:

```
frequency = clock / count
```

The hardware picks the clock (500 kHz, 5 MHz or 50 MHz) and shows which one in the status register.
The firmware averages 16 measurements. If no signal edges arrive for 20 measurements,
it shows 0 Hz.

The counter gets AF INPUT in the receiver and audio tests, and the demodulated signal in the
transmitter test. After a change it starts again, and nothing is shown until it has a reading.

## Audio filters

Three filters are available: 0.3-3.4 kHz band pass, wide low pass and 300 Hz low pass.
The low pass key switches between the last two. The wide low pass is shown as 50 kHz in RX
and as 15 kHz in TX and DUPLEX.

Each test has a filter of its own. The receiver test, DUPLEX and the audio test also have an AC/DC
coupling and, except the audio test, a modulation switch of their own. They are switched over when
the test starts. SINAD and DIST'N start with the band pass, and only dBV can be measured with DC.

## Bar charts

A bar chart is a column of special characters. Each character has 8 pixels of height, so 13 rows
give about 100 pixels. The firmware works out a percentage of full scale and draws:

- full cells below the top of the bar
- one partly filled cell at the top
- empty cells above

The scale steps up at 100 %, and down below about a quarter of full scale.

Some bars come in pairs, with the second one mirrored, to show positive and negative peaks.

## Scope

The trace is drawn by analog hardware and never passes through the CPU. The firmware:

- sets the vertical gain and the timebase (a counter in the Am9513)
- draws the grid and scale labels with characters
- limits the voltmeter ranges so that the display stays valid

The trigger path also feeds the audio counter. With bar charts showing, the firmware makes the
trigger gain follow the voltmeter range, so the counter keeps working.

## Transmitter test

### Tuning the receiver

The measuring receiver has a 110 kHz IF. It uses a harmonic of a local oscillator:

```
offset = frequency + 110 kHz
n = floor(offset / 13.8 MHz + 1)
word = (offset - n * 10 MHz) * 0.00376 / n
```

If `word` comes out below 5640, the low band is used instead:

```
n = floor(offset / 3.1 MHz + 1)
word = offset * 0.00376 / n
```

### Automatic or manual

In automatic mode, the firmware tunes to whatever the RF counter measures. It retunes once two
readings in a row are more than 5 kHz away and agree within 1 kHz, or after three readings in a
row that are more than 5 kHz away. In manual mode you enter the frequency, and the screen shows the
offset of the measured signal from it.

### Until the receiver is there

The local oscillator (11.5 to 13.8 MHz) follows its tuning word slowly, and the CPU cannot read whether
it has got there. On one instrument, the IF was away for 0.6 s per MHz of the oscillator's change. Then
it swung for another 0.2 to 0.7 s: the power came and went, and the demodulator gave bursts of up to
12 kHz. How far the oscillator has to go does not follow from the frequency. From 68.85 to 68.95 MHz it
crosses its whole range, because another harmonic is used.

The power is measured at the IF, so it shows when the receiver is there. After every change of the
tuning word the modulation readings stay empty and the peak detectors are off, until three readings of
the power in a row agree within a sixteenth. Without a signal this ends after 5 s. Then the modulation
readings start anew, as after a change of test.

This does not apply when the receiver follows readings of the RF counter that do not agree, as it may
then be retuned again and again. Nor does it apply in the self test, which has waits of its own.

### RF counter

The RF counter gives nine decimal digits, read one at a time. It starts with a coarse gate. With a
stable signal between 0.4 and 200 MHz, it moves to a fine gate. The fine gate counts 1 Hz or
10 Hz, depending on a parameter.

Every start sets the gate timer up from scratch, so the counter also recovers when the timer was left
in an odd state. For the first millisecond after a start the firmware does not look at the status,
which still says "done" from the time before. The transmitter test and DUPLEX start a new count when
they begin, and the transmitter test does when SELECT changes the socket or when the power range
moves the pad relays. At a resolution of 1 Hz, where the fine gate takes a second, a new test or
socket begins with the coarse gate of 0.4 s, so that another transmitter is found sooner. The new
count starts 20 ms later, once the relays have settled; a gate open
while they move counts too little. The main loop does not wait for it. After the change to the
transmitter test, the power range first steps to the signal, so the first count comes a few tenths
of a second later than it would without these waits.

### Measurement cycle

The transmitter measurement repeats these steps, one per poll:

1. Read positive peak, start negative peak.
2. Set peak hold and power range, wait until settled, read negative peak, start power. The two
   peaks make the reading of the modulation.
3. Optional: distortion.
4. Select peak path and read power.
5. Read the auxiliary input.

After a change of test or demodulator, or of the socket with `SELECT`, the firmware waits until the
circuits have settled, drops the last conversion and begins with the power. The peak detectors are
off until then. They rise within milliseconds and fall with a time constant of 0.9 s, so they would
hold the noise of the change for seconds. The first peaks are measured in the highest range. A
reading is shown once a second cycle confirms it. As long as the peaks fall by more than 3 % from
one cycle to the next, they still belong to the signal before the change; after 5 s they are taken
in any case. Peaks at full scale do not count either while there is a higher range.

The transmitter test, also after `SELECT`, and DUPLEX begin in power range 6, with the 20 dB pad in,
for a strong transmitter. The pad is also in front of the RF counter and the measuring receiver.
Behind it a weak transmitter is counted wrong, and the demodulator gives noise or nothing: on one
instrument, 20 mW at 145.5 MHz read as 210 MHz for a second. The power range goes down by one step
per cycle, and range 3 is the first without the pad. Until the pad is out, or the power needs no
lower range:

- a reading of the RF counter counts only if it is within 5 kHz of the receiver's frequency,
- the modulation readings stay empty.

### Power

```
V = ADC * 6.052 * volts per count * EEPROM correction
P in mW = 20 * V * V
```

This is correct for a socket loss of 20 dB, the pad of the N socket. For other losses the
reading is scaled to match, so the BNC socket (0 dB) reads a factor of 100 lower, and an
external attenuator raises the reading by its value.

The correction comes from EEPROM tables, interpolated by frequency and depending on the range.

### Modulation

```
value = average of positive and negative peak * volts per count * scale
```

The scale is 0.2 for FM (kHz), 1 for AM (%) and 0.1 for phase modulation (radians).

### AF generator

The audio output has three ranges, by DAC counts per volt: 100, 400 and 1000.
It uses the fixed source for exactly 1 kHz, otherwise the variable oscillator.

The level is entered with the V, mV or uV key and shown in uV below 1 mV. The DAC steps are
10, 2.5 and 1 mV, so a few mV cannot be set finely at the output itself. With the AF GEN ATTEN
accessory the generator works at a higher level, and the steps at the output shrink by the
same factor: 31.6 uV behind 30 dB. The screen shows the level that really leaves, after the
DAC step and the attenuator, not the value typed.

## DUPLEX

DUPLEX tests a transmitter and a receiver at the same time. The RF generator stays on, as in
the receiver test. The measuring hardware is shared, so the firmware takes turns:

```
two transmitter cycles -> switch -> two receiver cycles -> switch -> ...
```

Only one modulation reading comes out of each turn, so it is shown without smoothing. A change of
demodulator starts the transmitter's turn again.

The transmitter's first turn is longer. It goes on until there is a modulation reading and the power
range stands, but for no more than 1.5 s, as the receiver has to be measured too. The same holds for
the first turn after a change of demodulator, and after the receiver has got to another frequency. While
it is on its way there, the turns go on, but the transmitter's is as long as a first one once there is
power at the IF.

The change from AF INPUT to the demodulated signal gives a jump on the way to the peak detectors,
which lasts 10 to 20 ms. They would hold it for seconds, so they stay off for the first 20 ms of the
transmitter's turn, and the 65 ms of settling start again when they come on. Without that, one
instrument showed up to 1.9 kHz of deviation for a transmitter that had none, depending on the signal
at AF INPUT.

The audio counter has the demodulated signal during the transmitter's turn and AF INPUT during the
receiver's. `FREQ` is the transmitter's: counting starts when the circuits have settled after the
switch to the transmitter (`EE00` bit 2), and the periods up to the end of its turn make one reading.

DUPLEX starts with the measuring receiver on the frequency of the transmitter test, also on one
that came by `RECALL`, and follows the transmitter from there.

A transmitter can also be too weak for the RF counter without the pad. Its readings are wrong then
and mostly differ from each other. So the first `FREQ` shown is one that agrees with the reading
before (within 1 kHz) or with the receiver's frequency (within 5 kHz), or else the third reading.
From then on every reading is shown.

DUPLEX has its own settings, separate from RX and TX. Its generator step sizes come from RX.
Modulation and AF generator frequency are fixed at 1 kHz.

There are two connection types:

| | Two port | One port |
|---|---|---|
| Generator output | BNC | N socket, shared with the transmitter |
| Transmitter input | N | N |
| Level range | -120 to -40 dBm | -140 to -80 dBm |
| Attenuation | as BNC | -level - 26 dB |
| Power reading | as usual | times 4, with one extra correction |

The modulation type of the transmitter measurement follows the generator's type.

## Self test

`HELP`, `SELF TEST` runs 13 tests one after the other. The generator feeds the measuring circuits
internally, so no leads should be connected. In `CHANGE PARAMETERS`, the `TX` key runs the same
tests one at a time with a `NEXT TEST` key.

| Test | Checks | Limit |
|---|---|---|
| 1.0 - 1.4 | RF counter against the generator at 20, 111, 218, 340 and 480 MHz | 50 Hz |
| 2.0 - 2.3 | Power meter against the generator at 300, 849, 20 and 20 MHz | 2 dB |
| 3.0 - 3.3 | Modulation meter: FM 400 Hz and 1 kHz, AM 1 kHz, PM 1 kHz, at 210 MHz | 10 %, and 1 Hz for the frequency |

The measuring cycle is that of DUPLEX without the receiver's turns, so that the smoothed modulation
reading has time to settle. It starts without the 20 dB pad, which would hide the generator from the RF
counter. Each test tunes the receiver. The generator needs about 3 s to settle within a few hertz after a
change of frequency, so the RF counter tests wait 3 s and rate the count that starts then. The power
tests read after 1.5 s, like the original, because the detector creeps up for some seconds.
The generator runs with its frequency response correction, if there is a table (see [gpib.md](gpib.md)),
so the power tests rate the level that it has in the other modes.

A failure shows a two-digit code. The first digit is the test group. The operating manual has the
list. The last failure code of each group is kept in the EEPROM. Each result also shows what was
measured and how far it is from the expected value, so a marginal unit can be seen.

## Calibration data menu

This menu shows and changes any memory byte or hardware register. It is the way to correct
calibration values by hand, and to switch single register bits when testing hardware. Measurements
stop while it is open, so a value written to a register stays there. Registers cannot be read back,
so the value written stays visible in the `WRITE` column. To open it, press `HELP` on the first `CHANGE PARAMETERS` page, then
`2`, `9`, `5`.

Addresses are entered as five decimal digits. The arrow keys step the address by 1 or 10. A write
needs `ENTER DATA`, up to three digits, and `ENTER DATA` again.

**Writing the wrong value can spoil the instrument's calibration. Make a backup of the EEPROM first.**

## Hardware register menu

The `REGISTERS` key in the calibration data menu opens a page for each control register, with the
meaning of each bit. The VARIABLE control or the `LEVEL` arrows choose a field. `SELECT` steps it up,
`DEL` steps it down. Digits followed by `dB` set a value. The `FREQ` arrows change the page, and the
last page shows the inputs live.

The control registers cannot be read back, so the page shows the last value written, or `--` if
there was none. Measurements stop while the menu is open, so a value stays set. A label saying
`MAYBE` or `UNKNOWN` means we are not sure about that bit. Fields marked `LOCK` are strobes, where
a single change would only clock rubbish into the circuit. After a write to the synthesizer data
register the firmware loads the generator's frequency again.

## Audio test

Pressing `AF GEN` in the receiver test turns the instrument into an audio test set. The AF generator
and the AF voltmeter run together, so a filter or amplifier can be measured between `AF GEN OUTPUT`
and `AF INPUT`. The voltmeter, filters, distortion and dB readings work as in the receiver test. SINAD
and S/N are not available. The second reading starts as dBV. DIST'N measures the audio test's own
tone, so it does not matter whether the modulation of the receiver test is on. The RF generator is
parked at 100 dB of attenuation.

A second tone of 1 kHz can be added with `TONES`.

## Tones

The `TONES` key opens a menu. It offers different things in the receiver and transmitter tests.

**Sub-audible tone (RX).** The fixed 1 kHz source keeps modulating, and the variable oscillator adds
the low tone on top. FM uses a fine range of 10 Hz per DAC count. `SAT` appears beside the
modulation frequency. Entering a new modulation frequency switches it off.

The tone has the modulation kind of the generator, so its level takes only that unit: `%` for AM, up
to 99 %; the PM key (rad) for PM; Hz or kHz for FM. FM and PM go up to 2.55 kHz or 2.55 rad, and a
larger value sets that. Another unit key, or a value below 0 or above 99 %, leaves the entry open.
Typing a modulation level of another kind switches the tone off, and a tone level that the new kind
does not take becomes 0.

**Two tones (TX).** The AF generator output carries the variable frequency and the fixed 1 kHz at
the same level. `2T` appears beside the AF generator.

**Sending calling tones (RX, DUPLEX).** The list holds up to 11 tone numbers from a standard. The
variable oscillator modulates the generator and its frequency is changed tone by tone. A pause
sets the level to zero. Burst sends the list once. Continuous repeats it with a pause of two tone
lengths, and shows `TS` on the main screen; S/N has no reading meanwhile. The fifth tone from the end
can be extended, and all tones can be shifted by up to 9 %.

**Receiving calling tones (TX).** The firmware takes every new reading of the audio counter. Above
about 900 Hz the counter measures ten periods (measured; the manual says 1.2 kHz), so
a tone of 25 ms, the shortest in the specification, gives only two or three readings, and one of
them mostly spans the step from the tone before. Readings outside 300 Hz to 3.4 kHz are ignored. A
tone is taken when two readings in a row differ by more than 10 Hz from the last tone, and its
frequency is the second of them; whether the two agree is not checked. So a tone with one clean
reading is not lost, but when the reading over the next step comes second, that mix is taken as its
frequency. 800 ms of silence, or 12 entries, ends the measurement. Each tone is matched to the
nearest number in the standard if it is within 5 %, and marked with `X` if the error is over 2 %.
(The character set has no asterisk.)

**User-defined standard.** 15 frequencies and one duration, kept in the EEPROM. They replace a
standard for both sending and receiving.

## Overload warning

The input protection is done by the hardware. The BNC input disconnects itself at about 1 W, and
the N socket pad has a temperature sensor. Both report on the same status bit, so the firmware
cannot tell them apart. The extra line on the warning screen is only a guess from the active socket.

While the bit is set, everything else stops, and keys and the knob are ignored:

1. The screen shows `REMOVE RF INPUT` in large letters.
2. After about 2.3 s the warning tone starts. It is a rising sweep from about 1.7 to 3.3 kHz,
   about 0.1 s long and repeated. The firmware selects the band pass and toggles one of its
   switches at audio rate. The tone leaves through the band pass, so it has to stay below about
   3.4 kHz to be heard. The hardware turns the volume up by itself.
3. When the bit clears, the filter is restored and the instrument goes back to measuring, as
   after the GPIB command `RS`. HOLD, a half-typed entry and a `STORE` or `RECALL` prompt end. An
   open HELP or TONES page is drawn again.

## Keys and number entry

Most settings follow one pattern:

1. Choose a group: `RF GEN`, `SET MOD` or `AF GEN`.
2. Choose a field: `FREQ` or `LEVEL`. The label turns reverse-field.
3. Type digits. They appear on the screen.
4. Press a unit key to finish.

A value out of range stays on the screen and is not used.

In the transmitter test, `FREQ` or `RF GEN` alone selects the transmitter's frequency. After
`AF GEN`, `FREQ` is the AF generator's, until `TX` or `RF GEN` is pressed. A value that ends with `MHz`
always goes to the transmitter.

`RX=TX FREQ` fetches the frequency from the other test. In the transmitter test the generator's
frequency becomes `TX FREQ`, as if typed. In the receiver test the generator takes the transmitter's
frequency, the typed one or the one measured last. In DUPLEX it takes the one measured last. A
frequency outside the generator's range leaves the generator as it is.

`INCR` before the digits sets a step size for the arrow keys. The knob changes the value by
its smallest step and ignores the step size.

### Arrow keys without a step size

In the receiver test, with no frequency step size set, the `FREQ` arrows move the generator to
the middle of the next amateur band up or down: 160 m to 70 cm, as listed in `fw/ham.c`. The
band the generator frequency lies in is shown below it. In the transmitter test, with no AF
frequency step size, the `FREQ` arrows tune the receiver to the middle of the next band, as a
typed TX frequency would; the band is shown beside the TX frequency.

In the receiver test, with no level step size set, the `LEVEL` arrows move the generator level
to the next S step: S0 to S9 in steps of one S unit (6 dB), then S9+10 dB to S9+60 dB in steps
of 10 dB. Steps beyond the level range of the socket, after an external attenuator, are left
out. S9 is -73 dBm below 30 MHz and -93 dBm from 30 MHz, as IARU Region 1 recommends. After the
first S step, the level is also shown in S units below it, such as `S9+20dB` or `S7+2.5dB`,
until a level is typed or recalled.

Neither applies in DUPLEX or the audio test.

## Store and recall

There are 37 storage slots of 45 bytes in the EEPROM. See [data-formats.md](data-formats.md).

A STORE takes up to half a second, as each byte that changes needs 10 ms. It marks the slot first and
takes the mark away last. `RECALL` of a slot with the mark, because the instrument was switched off in a
STORE, or of one that was never stored, changes nothing.

## Power-on

1. The NOVRAM's saved copy is loaded into its RAM.
2. The firmware keeps that data for `RECALL 00`.
   On the RP2350 board, holding HOLD DISPLAY while switching on stops here: the processor
   waits in its USB boot loader for new firmware, as after `picotool load -f` (see
   [architecture.md](architecture.md)). This comes after the recall, because the NOVRAM
   saves its RAM again when the power fails.
3. It starts with default settings: RX, 300 MHz, -100 dBm, 1 kHz FM at 1.5 kHz deviation,
   N socket, 0.3-3.4 kHz filter. The AF generator starts at 1 kHz and 10 mV, as the level
   leaves the AF GEN ATTEN accessory if one is set.
4. If `STORE FUNCTION` is set to `RECALL`, it then does `RECALL 00`, so the instrument
   carries on where it was switched off. A damaged or never stored NOVRAM copy is not used:
   the instrument then stays on the default settings. A single damaged value keeps its default.
   Holding HELP while switching on skips `RECALL 00`, as a way out of a stored state that does
   not work. The key does nothing else then.
   There is no `RECALL 00` either after the firmware has hung and was started again by the watchdog
   of the RP2350 board. The receiver test then shows `RESTARTED AFTER THE FIRMWARE HUNG`.

While running, the firmware keeps the current settings in the NOVRAM. When power fails, the
NOVRAM hardware saves them by itself.

A GPIB device clear returns to the receiver test with the default settings, from any mode, and
closes any menu, the self test and the calibration data menu included. It does not change what
`RECALL 00` gets.

## HELP and parameters

The HELP key opens a menu on the soft keys, and measurements stop while it is open.
`CHANGE PARAMETERS` holds settings that stay in the EEPROM. See
[data-formats.md](data-formats.md).

On the first page, `STORE FUNCTION` steps through `ON`, `OFF` and `RECALL` with the DUPLEX key.
`OFF` blocks STORE and GPIB memory writes, as in the original. `RECALL` allows them, like `ON`,
and also starts with `RECALL 00` after power-on, unless HELP is held while switching on.

The second page has the AF accessories and the external attenuators:

- **AF 600 ohm dBm accessory** (RX key, on or off): readings are in dBm relative to 0.7746 V.
  AF generator level can be entered in dBm.
- **AF GEN ATTEN accessory** (DUPLEX key): an attenuator after AF GEN OUTPUT. The AF generator
  level is shown and entered as it leaves the attenuator, and the generator makes up for it.
  A reverse-field `A` next to the level marks this. The original only knows a fixed 20 dB.
- **External attenuators** (TONES key for the N socket, BAR CHART key for BNC): they change the
  RF level, its limits and the power reading. A reverse-field `EXT` next to the level or power
  reading shows that the socket in use has one.

The three attenuators are set the same way, in 0.1 dB from 0 (off) to 30 dB for AF GEN and to
40 dB for the external ones. After SET, type the
value and end it with dB or dBm. The VARIABLE control works too: its first step shows the
stored value, each further step changes it by 1 dB. As with a typed value, it is stored only
with dB or dBm. Another SET key, CONTINUE or RETURN drop it. Typing replaces it.

During HOLD, the HELP key prints the page of readings, if the GPIB address switches are set
to talk-only for a printer.
