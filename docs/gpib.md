# GPIB

The instrument is controlled with two-letter commands. Numbers can follow a command.
Lines end with LF, ETX, ETB or EOI. A line can have up to 128 characters before its end; a longer
one is dropped as a whole and sets the buffer overflow bit of the status byte. A number after a
command goes up to 65535; a larger one is refused with a data error.

Number characters typed in a command act like the keypad.

## Commands that press a key

| Command | Key | Command | Key |
|---|---|---|---|
| `TX` | TX | `RX` | RX |
| `DX` | DUPLEX | `TN` | TONES |
| `BC` | BAR CHART | `SC` | SCOPE |
| `HP` | HELP | `AG` | AF GEN |
| `RG` | RF GEN | `SM` | SET MOD |
| `RT` | RX=TX FREQ | `FR` | FREQ |
| `LV` | LEVEL | `DI` | INCR |
| `ST` | STORE | `RC` | RECALL |
| `MZ`, `VL` | MHz or V | `KZ`, `MV` | kHz or mV |
| `HZ`, `UV` | Hz or uV | `DM` | dBm |
| `DB` | dB | `FM` | FM |
| `AM` | AM% | `PM` | PM |
| `FU`, `FD` | FREQ up, down | `LU`, `LD` | LEVEL up, down |
| `VD`, `VU` | VERT expand, compress | `TD`, `TU` | HORIZ expand, compress |
| `RP`, `SW` | REP, SINGLE | `XA`-`XG` | The seven mode keys, as soft keys |

## Other settings

| Command | Meaning |
|---|---|
| `AC`, `DC` | Input coupling |
| `FIn` | Filter: 0 band pass, 1 low pass, 2 300 Hz |
| `HDn` | Hold display: 0 off, 1 on |
| `MDn` | Modulation: 0 off, 1 on |
| `SNn` | Second reading: 0 dBV, 1 SINAD, 2 S/N, 3 distortion |
| `SNx` | Any other number starts a sensitivity search for x dB, see below. Not in the original. |
| `IPn` | Input socket: 0 BNC, 1 N. In DUPLEX: 1 two port, 2 one port |
| `PD`, `EM` | Show voltages as PD or EMF. A level in volts keeps its number and so moves by 6 dB. Stored permanently. |
| `EV`, `DV` | Enable or disable the VARIABLE knob in remote |

## Reading

| Command | Meaning |
|---|---|
| `RDn` | One reading, see below |
| `RD39` | A whole page of settings and readings |
| `RD40` | Results of the last self test, see below. Not in the original. |
| `RD41` | State of the sensitivity search, see below. Not in the original. |
| `VN` | Software version |
| `ER` | Number of the last entry error |
| `SK` | Report the next key pressed, in remote |
| `SV` | A command string that restores the current settings |
| `PEm` | One memory byte. m is decimal, 57344 (`E000`) or higher. |
| `PG` | Empty the output buffer |
| `TF`, `TE` | Readings 14 to 25 give the received tones as frequencies, or as numbers and errors |
| `LF`, `EX` | End of output: LF with EOI (default), or ETX with EOI |
| `BP` | Beep |
| `UC`, `LC` | Units in upper case only, or mixed |

| n | Reading | n | Reading |
|---|---|---|---|
| 1 | RF counter | 7 | SINAD, S/N or distortion (RX) |
| 2 | Power | 8 | Distortion (TX) |
| 3 | Modulation frequency | 9, 10 | Positive, negative peak |
| 4 | Modulation level | 27, 28 | Generator frequency, level |
| 5 | AF frequency | 29, 30 | AF generator frequency, level |
| 6 | AF level | 31, 32 | Modulation frequency, level setting |
| 14-25 | Received tones 1-12, as frequencies | 26 | Tone standard |
| | | 33, 34 | RF frequency and level increment |
| | | 35, 36 | AF generator frequency and level increment |
| | | 37, 38 | Modulation frequency and level increment |

### Self test

`HP` followed by `SC` starts the self test, as the keys `HELP` and `SCOPE` do. It takes about 45 s.
`RD40` can be sent while it runs and after it is closed, until power is switched off. It returns one
line per test, with the error code of a failure and what was measured:

```
1.0 PASSED +10Hz
1.1 FAILED 13 +120Hz
1.2 ACTIVE
1.3 -
```

`ACTIVE` is the test that runs now, or the one at which the self test was cut short. `-` did not run.

### Sensitivity search

`SN` with a target from 1 to 40 dB starts the receiver sensitivity search, as a target typed at the front
panel does: `SN12`, `SN12.5`. It searches for the reading that is shown, SINAD or S/N, and for a SINAD if
neither is, so `SN2 SN20` searches for 20 dB S/N. `SN1` to `SN3` choose the reading; write `SN3.0` for a
target of 3 dB. The search runs in the receiver test only, and not during HOLD; elsewhere `SN12` gives a
data error.

`RD41` returns the state. Readings do not disturb the search, but a command that acts as a key ends it.

| `RD41` | Meaning |
|---|---|
| `OFF` | No search |
| `CHECKING` | At S9, waiting for the receiver. Behind it, separated by commas, what has to be put right: `AF LOW`, `AF HIGH`, `FREQ NOT 1kHz`, `RATIO LOW`, `MOD OFF` |
| `SEARCHING` | On the way |
| `FOUND` | Finished; `RD28` gives the level |
| `LEVEL LIMIT`, `UNSTEADY`, `S9 OUTSIDE` | Finished without a result |

## Writing to memory

| Command | Meaning |
|---|---|
| `SE`, `SD` | Allow or block memory writes. Stored permanently. |
| `POm,n` | Write one byte |
| `DUm,n,...` | Write up to 64 bytes |

**These can overwrite calibration data.** `SV` output contains these commands. Do not send it to
an instrument unless you mean to.

Save the EEPROM first with `tools/eeprom_backup.py backup FILE`; `restore FILE` writes it back. The
firmware can be built with a lock on the calibration data (`HAL_PROTECT_EEPROM`, off by default). `PO`
and `DU` then leave such a byte as it is and report a data error if it should have changed. The rest of
a `DU` line is written.

A `DU` to `EC00`-`EC3F` is kept in memory and applied by the next `RS`. While HELP (a running
self test included) or TONES is open, the settings take effect when the menu closes, as in the
original; a device clear drops them.

In the original firmware:

- `DU` counts up only the low byte of the address. A block must not cross a 256 byte page, or the
  rest goes to the start of the same page.
- While memory writes are blocked (`F6BB` not zero), the numbers after the refused command act like
  the keypad. Read `F6BB` with `PE63163` first.
- A line can have up to 126 characters, LF included. A longer one is dropped with the buffer
  overflow bit, and so is the line after it.
- Numbers above 65535 count on from 0: `PO130816,1` writes to `FF00`.

`tools/eeprom_backup.py` saves the EEPROM to a file, compares it with a file and restores it. It
takes care of these points. `backup` and `diff` only read; `restore` shows the changes and asks
before it writes. It needs an AR488 adapter and Linux, and takes about 40 seconds for a backup.
Meanwhile the screen of the instrument shows only a message.

```
tools/eeprom_backup.py backup my2955.bin
tools/eeprom_backup.py diff my2955.bin
tools/eeprom_backup.py restore my2955.bin --calibration-only
```

Tested against the original firmware in the emulator. On a real instrument, `backup` gave the same
file as a programmer that read the chip, and `restore` changed one unused byte and set it back.

`tools/calibrate_level.py` calibrates the RF generator level against a SCPI spectrum analyser on
the network, as the service manual does with a power meter: a live reading for R32 on AB6, the
eleven 1 dB trims (`F70C`-`F716`) and the twelve 10 dB step offsets (`F700`-`F70B`). With our firmware,
`pad` also calibrates the pad of the N socket (`F694`) against the BNC socket. `measure`
only reads. `trim`, `steps` and `pad` save the whole EEPROM to a new file first, show the proposed
values and write them only after `YES`; `trim` and `steps` then measure again. The analyser limits the absolute
accuracy; the 1 dB and 10 dB steps are relative and much better.

```
tools/calibrate_level.py --analyser 192.0.2.10 measure --steps --out level.csv
tools/calibrate_level.py --analyser 192.0.2.10 r32
tools/calibrate_level.py --analyser 192.0.2.10 trim
```

The signs of both corrections were checked against the original firmware in the emulator. `measure`
has been run on a real instrument, `trim`, `steps` and `pad` have not.

With the new firmware the same script measures and writes the frequency response table:
`measure-response` measures the level at the N socket from 0.4 MHz up against 300 MHz, with the table as
it is (`--off` switches it off meanwhile). `response` switches the table off, measures, proposes a new
table, and after `YES` saves the old one to a file, writes the new one and measures again. `--max-mhz`
ends the table early. `save-response FILE` only reads. The analyser's and the cable's own frequency
response enter the table; `--cable` takes the cable's loss over frequency.

```
tools/calibrate_level.py --analyser 192.0.2.10 measure-response --max-mhz 100
tools/calibrate_level.py --analyser 192.0.2.10 response --max-mhz 100 --save old_table.csv
```

On a real instrument, `measure-response` has been run, and a table was written with the commands that `response` uses
and then checked. `response` as a whole has only run against the firmware in the emulator.

## Screen

| Command | Meaning |
|---|---|
| `CS` | Clear the screen |
| `WRc,r,text` | Write text at column c, row r |
| `SP` | Stop updating the GPIB indicators |
| `RS` | Restore the normal screen and go back to measuring, see below |
| `DS`, `ES` | Stop or allow all writing on the screen, including `CS`, `WR` and `BX` |
| `BXn,m` | Boxes beside the mode keys. n: bit 0 is the top key. m: length, plus 64 to clear the screen first, 32 for `CONTINUE`, 128 for `RETURN`. |

`RS` draws the whole screen of the present mode again and undoes `CS`, `WR`, `BX`, `DS`, `SP` and
`BD`. It also ends HOLD, a half-typed entry and a `STORE` or `RECALL` prompt. The selected field
stays, an increment too, as in the original: the next digits go there. Readings stay readable; the
screen shows them again with the next measurement. An open HELP or TONES page is drawn again; the
original goes back to the first page of HELP.

## Remote state

In the remote state, the front panel is locked and the screen shows `REM`.

The HELP key returns to local, unless the controller has sent Local Lockout. A `LCL` box beside
the key shows when that is possible. `ADR` shows when the instrument is addressed. As in the
original, HELP (with the self test) and TONES leave these indicators out; they come back when the
menu closes.

## If the interface takes the bus over

The uPD7210 on the GPIB board can also be a controller. It becomes one when it reads the command Take
Control (`09h`) while the instrument is addressed to talk. A controller ends every serial poll with
Serial Poll Disable (`19h`), one bit away from that, so a data line that fails for a moment is enough,
such as in a bad connector. From then on no instrument on the bus answers.

The firmware looks for this all the time, also while a program has the USB serial port open. After
100 ms it resets the chip, which frees the bus. The status byte, answers not read yet and all settings
stay. The instrument is local until it is addressed again, and a Local Lockout has to be sent again.
With `DG1` a debug message tells about it.

The service manual lists an Intel 8291A in the place of the uPD7210. That chip has no controller part, so an
instrument with it cannot block the bus in this way. As the original does, the firmware finds out at start
which of the two is fitted, because the HELP key needs another command to return an 8291A to local.

The original firmware does not look for it, so there the bus should stay blocked until the controller
sends Interface Clear (`++ifc` on an AR488), or until the instrument is switched off. We conclude this
from its code and the data sheet of the chip; it has not been tried.

## Status byte

The controller reads this with a serial poll.

| Bit | Meaning |
|---|---|
| 7 | Data ready |
| 6 | Service request |
| 5 | An error has occurred |
| 4 | Numeric entry error |
| 3 | Data error, such as a value out of range |
| 2 | Abnormal operation |
| 1 | Syntax error |
| 0 | Buffer overflow |

`SQn` sets when a service request is raised: 0 never, 1 on errors, 2 on errors and data ready.
`SRQ` appears on the screen until the controller polls.

Reading the data clears bits 7 and 5-0. `PG` clears them too.

## Entry error numbers

`ER` returns these. They are only recorded in the remote state.
The operating manual does not list them.

| Number | Meaning |
|---|---|
| 0 | No error |
| 4 | Level too high |
| 5 | Level too low |
| 6 | RF frequency out of range |
| 10 | Increment too small |
| 13 | Modulation or AF frequency too high |
| 14 | Modulation or AF frequency too low |
| 16 | Wrong unit for modulation (original firmware only) |
| 17 | Wrong unit for AF level |
| 18 | Modulation or AF level too high |
| 21 | RF frequency entered with a level unit |
| 25 | Wrong unit for a level increment |
| 26 | Modulation frequency entered with a level unit |

## Commands beyond the manual

These exist in the original firmware but the operating manual does not list them.

| Command | Meaning |
|---|---|
| `RV` | Steps of the VARIABLE control since the last `RV`. Negative numbers have a sign; the original answers 65535 for -1. |
| `BDn` | Non-zero: bar charts are no longer updated. `RS` undoes it. |

## New commands

| Command | Meaning |
|---|---|
| `DGn` | Debug messages on the USB serial port: 0 off (at start), 1 on. RP2350 board only. |
| `FQ` | State of the frequency response table, see below: `state,points,stored fingerprint,fingerprint of this instrument` |
| `FQn` | Point n of the table, from 1: `kHz,correction` |
| `FN` | Start a new table in RAM, dropping the points collected so far |
| `FAf,c[,f,c...]` | Add points to the new table: f in kHz (1 to 2000000), c the correction in 0.01 dB (-2000 to 2000, positive raises the level). Frequencies must rise. |
| `FWn` | Write the new table of n points (2 to 64) into the flash and use it. Only while memory writes are allowed (`SE`). |
| `FE` | Erase the table. Only while memory writes are allowed. |
| `FOn` | 0: do not use the table until power-off or `FO1`; 1: use it again. Nothing is written. |

### Frequency response table

The level calibration in the EEPROM holds at 300 MHz and acts on all frequencies alike. With a table
of its frequency response, the firmware moves the RF generator's level at each frequency so that it
matches the level at 300 MHz, at both sockets and in one-port DUPLEX. Between two points the
correction is interpolated linearly; below the first and above the last point there is none, so a
table that ends at 100 MHz leaves everything above as it was. The correction acts as a change of the
attenuation by as much: the 10 dB steps and pads are those of the corrected level, with their usual
order and waits, and at the top or the bottom of the range the level goes no further than without a
correction. The self test runs with the correction too, so its power tests rate the level that the
generator has outside it. The parked generator of the transmitter test is not corrected.

The table is kept in the flash of the RP2350 board (format in [data-formats.md](data-formats.md)),
not in the EEPROM. It belongs to one instrument: it holds a fingerprint of the instrument's
calibration data, and in another instrument it is not used. The first page of HELP shows the state:

| State | Meaning |
|---|---|
| `ACTIVE` | The table is used |
| `OFF` | Switched off with `FO0` |
| `NO TABLE` | There is none |
| `BAD CRC` | The table is damaged |
| `INVALID` | Another format version, or points out of order or range |
| `OTHER INSTRUMENT` | Written in an instrument with other calibration data, or the calibration data from `F717` on changed since |

`FQn` answers the stored points also when the table is not used (`OFF`, `BAD CRC`, `OTHER INSTRUMENT`, and
`INVALID` with points out of order), so that a table can be saved before it is replaced. A command that is refused sets the data error bit; a table that the
flash did not take sets the abnormal operation bit. Erasing and writing the flash stops the whole
firmware for about 50 ms, at worst about 0.5 s: the screen, the keys and the measurements wait.
Tables measured on one instrument are of no use for another; keep them with that instrument.

```
SE
FN
FA500,250,2000,80,30000,-90
FA60000,-60,100000,-30
FW5
FQ
```

## Over the USB serial port

On the RP2350 board, the USB serial port takes the same commands. To the computer it looks like
an [AR488](https://github.com/Twilight-Logic/AR488) GPIB adapter in controller mode, with the
instrument as the one device on its bus, so programs written for an AR488 or a Prologix adapter
work unchanged. The answers are the bytes the instrument would send over the GPIB board.

A line that starts with `++` is a command for the adapter; any other line goes to the
instrument. CR or LF ends a line. Lines from a typical script:

```
++auto 0
++addr 6
++eot_enable 0
RD27
++read eoi
```

The instrument answers at the address on the GPIB board's switches; without the board it
answers at any address. The adapter starts with address 1, as an AR488 does. With REN asserted,
the first line puts the instrument into the remote state.

| Command | Meaning |
|---|---|
| `++addr [n]` | Address of the device to talk to, 0-30 |
| `++auto [0-3]` | Read after each line: 0 never, 1 always, 2 after a line ending in `?`, 3 continuously after `++read` |
| `++read [eoi\|n]` | Read the answer: up to the `++eor` sequence (CR LF), up to EOI, or up to character n |
| `++read_tmo_ms [ms]` | How long a read waits for a byte, up to 32000 ms. Default 1200 ms. |
| `++eos [0-3]` | Appended to each line: 0 CR LF, 1 CR, 2 LF, 3 nothing |
| `++eoi [0\|1]` | EOI with the last byte sent. With 1, only EOI ends a read, as with `++eor 7`: an end character or sequence is then not looked for. |
| `++eor [0-7]` | End of a read without a parameter: 0 CR LF, 1 CR, 2 LF, 3 none, 4 LF CR, 5 ETX, 6 CR LF ETX, 7 EOI |
| `++eot_enable [0\|1]`, `++eot_char [n]` | Append character n after a byte with EOI |
| `++spoll [n...\|all]`, `++allspoll` | Serial poll. One address gives the status byte; a list or `all` gives `SRQ:address,status` for a device requesting service. |
| `++srq` | 1 while the instrument requests service |
| `++loc`, `++llo [all]` | Go To Local, Local Lockout |
| `++ren [0\|1]` | REN. 0 returns the instrument to local and ends the lockout. |
| `++clr`, `++dcl` | Device clear |
| `++ifc`, `++trg`, `++unl`, `++unt` | Accepted, without effect on this instrument |
| `++mode` | Always 1, controller mode |
| `++default`, `++rst` | Default settings. `++rst` also releases REN for a moment. |
| `++savecfg` | Answers `EEPROM not supported.` |
| `++ver` | `Marconi 2955 serial GPIB, AR488 compatible, ver. 1` |
| `++verbose` | Echo and a `> ` prompt, for typing by hand |

Without a parameter, a setting answers its value. A wrong parameter answers `Invalid parameter`,
an unknown command `Unrecognized command`. ESC before CR, LF, ESC or `+` sends that character
as data.

Differences from an AR488:

- A read that can get no answer ends at once instead of after `++read_tmo_ms`. It returns
  nothing either way. Only `SK` makes a read wait for its time-out.
- The settings are not kept: opening or closing the port starts the adapter again with its
  defaults. This also releases REN for a moment, so the instrument returns to local. Lines the
  adapter had not yet taken when the port was closed are dropped.
- `++addr` takes 0 too: the adapter has no address of its own on this bus. An AR488 refuses its
  controller address, which is 0 by default.
- Commands for other devices or for the adapter's own hardware are not there (`++fndl`, `++ppoll`,
  `++send`, `++macro`, `++id`, `++help`, `++xdiag` and others), nor device mode.

Only one controller is in charge at a time. While a program has the USB serial port open, the
instrument ignores the GPIB board: lines sent over GPIB wait, and the remote state, `SK` and
service request of the GPIB board do not count. A printer in talk-only mode still gets its page.
When the port is closed, the GPIB board is in charge again. Each port has its own output, status
byte and remote state. HELP returns to local, unless the controller has sent Local Lockout.

Debug messages (`DG1`) start with `# `. They come between the replies, so leave them off while
a program uses the port. Each key press gives one line, also when the instrument is local again:
the key and whether it counted, the time until then, how many scans of the matrix were clear,
unsure (more than one column released the row), open or saw several keys, and the row and the
columns that released it in all scans and in any. A press that did not count shows what went
wrong. When the TONES page has decoded a sequence, the last 256 samples of the audio counter
(of a silence only the first) follow, one line each: microseconds from the first, the count,
`EE00` bits 4-3 and the frequency.

## Not done yet

`DR`, `BE` and `UR` are accepted but have no effect. They are also not in the manual. `DR` hides single
fields of the DUPLEX screen. `BE` and `UR` let a controller draw its own bar charts and readings.

`ET DT PR RR` and readings 11 to 13 belong to the RF directional power head, which is not supported.

A reading with no value answers `NULL`.
