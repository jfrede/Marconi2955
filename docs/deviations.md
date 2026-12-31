# Status and deviations

## Test status

Since 20 December 2026 the new firmware runs in a real instrument, a 2955, on the
[PicoCPU](../hardware/PicoCPU/SPEC.md) board. All modes work there, and nearly all functions have been checked
with measuring equipment: signal generators, a spectrum analyser, an oscilloscope, a frequency counter, a sound card,
and transmitters of up to 100 W, the stronger ones behind an attenuator. It has not run in a second instrument yet, nor
in a 2955A or 2955R.

"Emulator" is the comparison with the original firmware, both running in the emulator. Its hardware model is a
simplification, without real analog circuits. "Instrument" is what the new firmware did in the real one.

| Function | Emulator | Instrument |
|---|---|---|
| Keys, VARIABLE control, screen | Yes | Yes. 101 of 101 key presses counted once |
| Receiver test: voltmeter, SINAD, AF frequency | Yes | Yes, 10 mV to 1.7 V and 20 Hz to 20 kHz. S/N in FM with a transceiver |
| RF generator: frequency, level, modulation | Registers | Yes, against a counter and a spectrum analyser |
| Transmitter test: frequency, power, FM, PM, AM | Yes | Yes, 10 to 900 MHz, and with two transceivers |
| SSB receiver test | New function | Yes, USB and LSB with a transceiver, at 14.175 and 50.1 MHz |
| SSB transmitter test | New function | Yes, USB and LSB with a transceiver of 20 W at 51 MHz: the carrier within 5 Hz, 1 % AM with one tone |
| Sensitivity search | New function | Yes, with two transceivers, from the front panel and over GPIB: for a SINAD in FM, AM, USB and LSB, and for an S/N in FM. Repeated searches agree within 0.4 dB |
| DUPLEX | Yes, without real signals | Yes, with one and two sockets, with a signal generator as the transmitter and a spectrum analyser as the receiver. Not with a transceiver |
| AUDIO TEST, AF generator | Screens and registers; readings with the audio model | Yes. AF generator 20 Hz to 20 kHz and 10 mV to 2.5 V; into the AF voltmeter 0.6 % distortion at 1 kHz |
| TONES, sending | Screens and registers | Yes, the durations and frequencies of sequential tones |
| TONES, two tones | Screens and registers | Yes, in the audio test: both tones have the same level |
| TONES, sub-audible tone | Screens and registers | Yes, the tone squelch of a transceiver opens at its tone of 88.5 Hz and stays closed at the neighbouring ones |
| TONES, decoding | No, the emulator has no audio signal; tested with simulated samples | Yes, CCIR, ZVEI, DZVEI and EEA |
| Bar charts and scope controls | Yes | Yes |
| Overload warning | Screen and restore, with a simulated status bit | Yes, with 2 W at BNC |
| Store and recall | Yes | Yes, also `RECALL 00` after power-on. Not a STORE cut short |
| HELP and parameters | Yes | Yes |
| Self test | Screens and error codes, with simulated readings | Yes, all tests run and give plausible readings |
| Calibration data menu | Reading and writing, with our own access keys | Yes, a byte of the EEPROM written and set back, with no other byte changed |
| Hardware register menu | New function | Yes, going through the pages and fields |
| Front panel LEDs | Yes | Yes, all of them |
| GPIB commands and readings | Yes | Yes, over the GPIB board and over USB. Not every command |
| GPIB status byte, serial poll | Against our own hardware model only | Yes |
| GPIB remote state, return to local | Against our own hardware model only | Yes, the keys are locked and the HELP key returns to local. With Local Lockout the `LCL` box is gone and HELP does nothing |
| GPIB bus released after a fault | Against our own hardware model only | No |
| GPIB board with an Intel 8291A | Against our own hardware model only | No |
| Printing during HOLD | No, talk-only mode is not settable in the emulator | No |
| RF level correction over frequency | New function | Yes, measured, stored and checked |

The first tests in the instrument showed places where the firmware did not wait long enough for the hardware, which the
emulator of that time could not show (see "Timing" in the [hardware specification](hardware-spec.md)). They are fixed,
and the emulator has a real-time model since.

The original firmware was measured on the same instrument for comparison: voltmeter, SINAD, RF counter, power and FM at a
few frequencies, the RF level, and the commands `RD39` and `SV`.

## Deliberate differences from the original

### Better maths

| Item | Original | New firmware |
|---|---|---|
| Rounding of readings | 16-bit arithmetic, often truncated | Exact constants, correct rounding |
| AM of 0 % | A small residual DAC value | Exactly 0 |
| Zero with a sign | Can show `-0.0` | Shows `0.0` |
| Voltage display near a digit change | Truncates | Rounds, so 999.96 uV shows `1.000mV` |
| Typed value with more decimals than its field holds | Takes some, such as `1.23456` kHz of deviation, and refuses others, such as `100.123456` MHz | Rounds to the resolution of the field, a half step away from zero. The RF generator has steps of 50 Hz, and of 100 Hz from 530 MHz on, so `100.123456` MHz sets 100.12345 MHz |

These can change a displayed value in the last digit.

### Added or changed

| Item | Change |
|---|---|
| `LV4.5FM` | Accepted as kHz of deviation. In the original, the FM key does not finish the entry. |
| FM, AM and PM keys in the receiver test and DUPLEX | New. Outside `SET MOD`, `LEVEL` they set a test modulation at 1 kHz: FM with 3.5 kHz deviation, AM with 50 %, or PM with 3.5 rad. At 1 kHz the PM signal is the same as the FM one. The modulation is switched on, and a sub-audible tone stops, as after a typed modulation frequency. A half-typed entry in another field stays. In `SET MOD`, `LEVEL` the keys end the typed level as before. In DUPLEX the transmitter measurement follows the new kind. In the transmitter test the keys select the demodulator, as in the original. This works over GPIB too. In the original these keys do nothing outside `SET MOD`, `LEVEL`. |
| AM key pressed again, SSB test | New, from the front panel. In the receiver test the second press gives USB, the third LSB and the fourth AM again. The first press always sets AM with 50 % at 1 kHz, whatever the modulation was. USB and LSB are AM at 0 % and 1 kHz with the generator 1 kHz above or below the frequency shown. GEN FREQ stays the frequency the receiver is set to, and its 1 kHz tone goes through the SINAD notch. `USB` or `LSB` is shown in place of the AM depth; over GPIB the modulation level still reads `0%`. Another modulation kind, an AM depth other than 0 %, another modulation frequency or a sub-audible tone ends it. The generator stays within 0.4 to 1000 MHz: at the ends of the range the AM key leaves out the sideband that does not fit, and GEN FREQ stops 1 kHz earlier. In the transmitter test the demodulator stays AM, and TX FREQ shows the carrier: the frequency counted minus (USB) or plus (LSB) the AF generator frequency, the tone sent to the microphone input. The offset from a typed frequency is that of the carrier too. `USB` or `LSB` follows the AM reading on the screen, always in the same column. Over GPIB the AM key always sets AM. Not in DUPLEX or the audio test. Stored with the settings, see data formats. The original reads such a slot as AM at 0 % on the frequency shown. |
| Sub-audible tone level | A unit key that does not suit the generator's modulation, a value below 0 or an AM depth above 99 % leaves the entry open; the original sets `-5` Hz as 0 Hz. After a change of the modulation kind, which switches the tone off in both, a level that the new kind does not take becomes 0. The original keeps the number, so 500 Hz of FM shows as `1%` of AM. |
| Frequency steps finer than the RF generator's | An increment may be finer than the steps of the generator, such as 6.25 kHz from 530 MHz on. Each step then sets the nearest frequency that the generator can make, and the steps still add up: 600.0063, 600.0125, 600.0188 and 600.025 MHz. The original refuses such an increment, and cuts down one set below 530 MHz when the steps go past that. |
| `RX=TX FREQ` | The key fetches the frequency from the other test: in the transmitter test the generator's frequency becomes `TX FREQ`, in the receiver test the generator gets the transmitter's frequency, typed or measured last. In the original it only presets the generator from within the transmitter test. `RT` over GPIB still does that there. |
| `RF GEN` and `MHz` in the transmitter test | `RF GEN` alone selects the transmitter's frequency for typing, after `AF GEN` too, and a value typed with `MHz` always goes there. The original needs the `TX` key, which works too. |
| Low pass filter with SINAD or DIST'N | Stays when HELP or TONES closes and after `RECALL`, and in the transmitter test also when that is entered again. The original goes back to the band pass every time it draws the screen of a test, ours only when the receiver test, DUPLEX or the audio test starts (the audio test also by `RECALL`). |
| HELP text | Own wording, and no manufacturer's copyright line. The first page shows the version of the firmware, such as `1.1.1`. The last part goes up with every commit. A `+` at the end means that it was built with changes not committed |
| Calling tones | Timed from a millisecond clock in the main loop rather than an interrupt. A loop that takes long will make tones uneven. |
| EIA tones | Not offered. The firmware we studied only has EEA. |
| Self test | Uses the DUPLEX measuring cycle, without its receiver half, instead of a separate routine. Same frequencies, levels and limits as the manual. |
| RF generator after the self test | Goes back at once to what it had before, in the transmitter test to its parking level. The original leaves the level and frequency of the last step until HELP closes. |
| Self test screen | Shows the measured value and the deviation next to the result. The column layout differs for that. |
| Writing to the EEPROM | A byte that holds the value already is not written again, nor waited for. This applies to every EEPROM write, STORE and the GPIB commands `PO`, `DU`, `SE`, `SD`, `PD` and `EM` included. STORE of settings that changed little takes less time, and the EEPROM wears less. The original writes all 45 bytes of a STORE each time, 10 ms each. |
| Screen without its line sync | After a fault on the video board, each character is written after about 3 ms without the sync, so that the keys, GPIB and USB keep working. The original stands still until the sync comes back. |
| GPIB line or number too long | A line of more than 128 characters is dropped with the buffer overflow bit, and the next line is taken. A number above 65535 is refused with a data error. The original drops a line of more than 125 characters and LF, and the next line too. It counts numbers above 65535 on from 0, so a typing error could write to another address. |
| GPIB during the self test | Commands are taken while the test runs. A query is answered at once, and `XG` (RETURN) ends the test early and goes back to HELP, as the key on the front panel does. The original takes no byte until the test is over, so the controller waits and may time out; a command that gets through acts after the test. |
| GPIB interface that became the controller | A command disturbed on the bus can make the interface chip the controller in charge, which blocks the bus. The firmware resets the chip after 100 ms and so frees the bus, see [gpib.md](gpib.md). The original does not look for it. |
| `ADR` during HOLD | Goes off when the controller stops addressing the instrument, as outside HOLD. The original leaves it on until HOLD ends. |
| Calibration data menu | Own access keys. Shows the address and data in hex as well. Starts at `F000`. |
| RF level table | Measured on one instrument instead of taken from the original firmware, and set to the original's level there. With the same calibration data the level is the original's within 0.2 dB. |
| RF level changes | Always lower the level before moving the socket switch, and raise it after that. The original moves the socket switch first. With a level stepped down, a socket change, a recalled store and most changes of mode it also takes pads out before it puts others in, so the output can pass far above the old and the new level for a few milliseconds. The final settings are the same, and so are the waits, except that ours waits longer before it raises the level: 7 ms instead of 1.4 ms after the 10 dB pad goes in and after the socket switch moves, because both are relays, and 35 ms after a 40 or 20 dB pad goes in, because the original attenuator has latching actuators that take up to 24 ms (measured on one). On a device clear the original takes the 40 and 20 dB pads out for about 20 ms, as at power-on; ours goes straight to the default level. |
| VARIABLE control | The steps that came in since the last pass of the main loop are added up and set at once; the screen is redrawn once and only the characters that changed are sent. The value stops when the knob stops. The end value is the one single steps give. |
| Readings after a change of test or demodulator | A reading stays empty until there is one of the new test, and over GPIB it answers `NULL` meanwhile. The original goes on with what is left of the test before: in the transmitter test `MOD FREQ` shows the tone at AF INPUT for up to 2 s, the receiver test begins with a wrong `AF VOLTS`, and the last FM reading appears as an AM depth. Ours shows a number after 0.1 to 1.2 s. The peak detectors take seconds to fall, so the deviation stays empty for longer when the signal before the change was much larger, or was noise. It is right as soon as it appears, where the original's takes about 3 s to get there. Deviation and `MOD FREQ` start anew in the same way when the measuring receiver goes to another frequency, because it follows a transmitter or because one was typed. Its oscillator needs up to 2.4 s to get there (measured on one instrument), and until then the demodulator gives noise. So they stay empty until three readings of the power in a row agree, or for 5 s where there is no signal. In the emulator, the original shows up to 15 kHz for a deviation of 3 kHz then, and is right after 4 to 5 s. |
| Keys | A short touch is enough. A key counts once its contact has been the same for 2 ms, and the next key counts when it has been the same for 2 ms too; a contact that reads open for less than 2 ms meanwhile keeps its time; the same key counts again only after 30 ms without any key. Two keys held together count neither as a press nor as a release. The original waits for 40 ms of the same contact, so a short touch is lost. Only the keys held at power-on (HOLD DISPLAY, HELP) still wait 40 ms. A key held at power-on that gives no clear and steady reading within 1 s counts as none, so that a fault in the keyboard does not stop the start. A scan tries all eight columns and counts only when exactly one of them releases the row; the original takes the last one, and a worn contact that reads open for a moment can then give a key beside the one pressed. |
| AF counter | Read every 10 ms. A reading is the mean of the periods near the median of 250 ms, and periods during which the voltmeter stepped the trigger gain are left out; no signal is shown after 0.5 s without a period. A single reading of 2 is not taken as "no edges", as the counter also stands at 2 for a moment after every edge. Nor is a period of 2 taken as measured, and nothing above 200 kHz is shown. An edge between reading the hold register and saving the count writes its period there just before the save writes over it; over ten periods ours works that period out from the count at the last save and the time since, the original loses it. |
| SINAD, S/N and distortion without audio | `NO SIGNAL`, with an empty bar, and `NULL` over GPIB. The original shows 20 to 26 dB, the ratio of two readings near zero. |
| S/N while calling tones repeat | The reading stays empty, and is `NULL` over GPIB. S/N switches the modulation off and on again, which would disturb the tones. What the original does there is not known, as the emulator does not model the interrupt that times its tones. |
| AF VOLTS in DUPLEX with the modulation off | Follows the level. In the emulator, the original falls to its lowest range there and stays in it, so that it shows no more than 127 mV. |
| Tone in the loudspeaker beside a poor SINAD | Stays even. The original steps the gain in front of the loudspeaker by 20 dB several times a second, because the notch path amplifies tenfold and needs a higher range than the volts path. Here both paths use ranges with the same gain in front, so AF VOLTS has steps of 5 mV (50 mV from 1.3 V) where the SINAD is poor. Not in the transmitter test. |
| `SELECT` in the transmitter test | Starts the measurement anew. In the emulator, the original still reads the conversion of the socket before, in the range for the new one, and showed 0.60 W for 107 mW for 0.2 s. Our firmware did the same at first, on the instrument up to 15 W for 6 mW, and the deviation of the signal before faded out over seconds. |
| `LEVEL` of the transmitter in DUPLEX | Does not depend on AF INPUT. The original switches the peak detectors on in the same moment as the change from AF INPUT to the demodulated signal, which gives a jump that they hold. Our firmware did the same at first, and one instrument then showed up to 1.9 kHz of deviation for a transmitter that had none. The original itself was not measured. |
| Following a transmitter | In the transmitter test and DUPLEX the measuring receiver retunes once two readings of the RF counter in a row agree within 1 kHz and are more than 5 kHz away. The original waits for three such readings. A transmitter whose readings do not agree is followed after three here too. With a resolution of 1 Hz, both tests begin with the counter's gate of 0.4 s; the original keeps the one the last signal left behind, which can be the one of a second. Both tests begin with the 20 dB pad in, and behind it a weak transmitter is counted wrong. Until the power range is found, a reading that is not the receiver's frequency is neither shown nor followed. DUPLEX shows its first `FREQ` once a second reading or the receiver's frequency confirms it, or with the third reading; the original shows the first one, right or wrong. |
| TONES, receiving | The counter is read every millisecond. Readings close to each other make a run: within 2.5 % over ten periods (above about 900 Hz), within 1 % over single periods, where readings settle closer and DZVEI 13 and 14 lie 1.8 % apart. A run of two readings or more over 10 ms is a tone; of three or more the lowest and highest do not enter its frequency, as they may reach into the neighbouring tone. Over ten periods a tone of 25 ms gives only two or three readings, so a single reading waits until the next tone or pause shows whether it was a tone or a mix over the step (a mix lies between the two tones, and there is at most one per step); the first reading after a pause, or after the change to ten periods, may also be a part of them and is left out if that explains the rest as well. Over single periods a single reading is never a tone. A change of range parts two tones as a pause does. At a large step an edge of its own may split one count in two parts: two readings straight after each other, or a reading and one above the range right before or after it, are also tried as one count, which wins if it needs fewer steps or, for a reading and a part above the range, as many steps and a tone closer to the standard. A single reading may also be left out as a wrong count (the trigger missed an edge, or the firmware the short part of one of its own), which costs as much as a step without a mix and stands for the mix at that step; of two ways alike, a tone is kept only if it lies within 1 % of the standard. A single reading above 1.6 kHz is never a tone, as a tone of 25 ms gives three clean ones there. So a tone of 25 ms with one clean reading is neither lost nor read as the mix, which the original does at times. One reading outside 280 Hz to 3.6 kHz alone is ignored; two in a row are a pause, and so is no new reading for 25 ms, as the counter may then stand on its slow clock without showing one. A pause counts from the last reading in range, as the end of a tone gives one more, mostly far too low; when the counter showed no pause, the first reading after more than 12 ms without one is the time since its last edge and is left out. |
| RF socket | The receiver and the transmitter test share one choice of BNC or N, so a change between them stays with the equipment connected. The original keeps one for each test. A level that the new socket cannot have moves as with `SELECT` in the receiver test. DUPLEX keeps its fixed sockets, and the choice from before is back after it. |
| RF generator after a direct write | `PO`, `DU` and the two menus that write registers can put the synthesizer's digits out of step through `E001`. Ours prepares the dividers again after such a write, and on a device clear, and loads the frequency set last; the 10 dB pad in bit 7 stays as written. In the original every later frequency is wrong until it is switched off and on. |
| External attenuator | New. Set per socket on the second parameter page, with the two keys the original leaves free there, by typing or with the VARIABLE control. Changes the RF level, its limits and the power reading. |
| Pad of the N socket | Its real loss can be stored (`F694`), and the generator then makes up for the difference to 20 dB at the N socket, also in one-port DUPLEX. The original always assumes 20 dB, so one calibration cannot fit both sockets. Without a stored value the level is the original's. |
| AF generator attenuator | Set from 0 to 30 dB like the external attenuators instead of switched on or off at a fixed 20 dB. The level increment is shown after the attenuator too, like the level. |
| AF generator level display | Shows the level that really leaves, after the DAC step and the attenuator, instead of the value typed. |
| STORE cut short | Switched off in a STORE, the slot counts as empty, and `RECALL` of an empty slot changes nothing. In the emulator, the original takes the `FF` of an empty slot for settings and shows levels and modulation that make no sense. |
| STORE FUNCTION | Has a third state, `RECALL`: storing allowed, and power-on carries on with the settings at power-off. HELP held while switching on skips this once. |
| `RECALL 00` from a damaged NOVRAM | An image that fails the plausibility check (see data formats) is ignored and the settings stay as they are. |
| Recalled values out of range | A recalled value outside what the keys accept (deviation, AM depth, sub-audible tone, increments, manual TX frequency) keeps its previous value, or switches the tone or increment off. This applies to `RECALL` 00 to 37 and to a settings image sent over GPIB. |
| AF generator default level | 10 mV instead of 100 mV, which some modern microphone inputs do not take. With the AF GEN ATTEN accessory, 10 mV after it. A recalled AF level out of range gives this level too. While switching on, AF GEN OUTPUT is at zero first. |
| `FREQ` arrows without a step size | New. In the receiver test they go to the middle of the next amateur band, in the transmitter test they tune the receiver there. The band is shown below the generator frequency and beside the TX frequency. In the original they do nothing. |
| `LEVEL` arrows without a step size | New, receiver test only. They go to the next S step, S0 to S9+60 dB, and the level is then also shown in S units below it. In the original they do nothing. |
| `SINAD S/N` key from the front panel | The first press marks SINAD or S/N for a target, further presses switch. Over GPIB it switches at once, as in the original. |
| Receiver sensitivity search | New, receiver test only. A target typed after `SINAD S/N` and ended with `dB` makes the firmware search for the generator level that gives that SINAD or S/N. Over GPIB `SN` with the target starts it, and `RD41` gives its state. See principles of operation. |
| AF generator level in uV | New. The uV key (GPIB `UV`) is accepted for the AF level, and levels below 1 mV are shown in uV. |
| Overload warning | One extra line under the large letters says which input is the likely cause. The letters and the tone are our own design. |
| GPIB commands over USB | New, RP2350 board only. The USB serial port acts as an AR488 GPIB adapter with the instrument on its bus. See [gpib.md](gpib.md). |
| `DGn` | New GPIB command: debug messages on the USB serial port off (0) or on (1). The original answers it with a syntax error. |
| RF level over frequency | New, RP2350 board only. A frequency response table in the board's flash moves the generator's level at each frequency to match the level at 300 MHz, where the EEPROM calibrates it, at both sockets, in one-port DUPLEX and in the self test. It is interpolated between its points and does nothing outside them. The correction acts as a change of the attenuation by as much, so the 10 dB steps may switch at slightly other levels than without it, with the same order and waits. Each new generator frequency sets the level again when its correction differs. The table belongs to one instrument and is written with GPIB commands; the first HELP page shows whether it is in use. See [gpib.md](gpib.md). The original calibrates the level at one frequency only. |
| Firmware that hangs | New, RP2350 board only. The watchdog starts it again after 8 s, with the default settings and a notice on the screen. |
| Firmware update over USB | New, RP2350 board only. Asked for over USB, or by holding HOLD DISPLAY while switching on. Before the processor waits in its boot loader, the RF generator goes to its lowest level, modulation and AF generator go off, and the screen says so. |

### Small display differences

- After a rejected step, a typed modulation frequency stays as typed.
- After leaving DUPLEX, a typed TX frequency is shown as typed.

## Not done yet

| Item | Notes |
|---|---|
| Some GPIB commands | See [gpib.md](gpib.md) |
| RF directional power head | Forward and reflected power, VSWR, PEP. Rare accessory, left out for now. |
| Psophometric filter accessory | The original selects it automatically. Rare accessory, left out for now. |
