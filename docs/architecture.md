# Architecture

This project is a new firmware for the Marconi 2955 radio test set, written in C.
It aims to do what the original firmware does, not to copy how it does it.

## The rules we work by

- **Same functions, not a copy.** If the original rounds badly, we do the correct maths instead.
  We do not rebuild its oddities. Differences of a few percent or one pixel do not matter.
- **Original ROMs stay private.** Only our own code and our own descriptions are published.
- **Calibration comes from the instrument.** Read it from the EEPROM. Never hard-code a
  value measured on one instrument.
- **Be careful with the real instrument.** Writing to its EEPROM can destroy calibration data.
  Make a backup first.

## The pieces

```
fw/      the new firmware
emu/     an 8085 emulator with a model of the instrument's hardware
tools/   helper scripts
web/     the update page, see "The update page"
docs/    these files
```

The emulator can run the original ROM (you need your own copy). The new firmware can run
against the same hardware model. That lets us press the same keys in both and compare the
screen and the registers.

## Trying it out: the front panel in a browser

```
make -C fw panel
fw/build/panel --eeprom EEPROM.bin --rom ROM.bin
```

Then open <http://localhost:2955/>. Both files are optional and are only read, never written.
Without an EEPROM image, the instruments get the calibration data of ideal analog parts (every
correction 1, every trim 0, no options), so readings match the applied signals.

The `SUPPLY ON` switch on the panel switches the instrument off and on. Both firmwares then
start from cleared memory, as on the real instrument; the EEPROM and the NOVRAM keep their
contents. A key clicked while the instrument is off is held down while switching on and let go
after a second: HELP skips `RECALL 00` of the new firmware. HOLD DISPLAY shows the notice of a
firmware update for 30 seconds, as the RP2350 board would in its boot loader, then the new
firmware starts as usual.

Without `--state`, what the firmware stores (STORE slots, parameters, the settings at power-off
for `RECALL 00`) is lost when the browser's instrument ends: after `--idle` seconds without a
request, or when the panel program stops. With `--state DIR`, the EEPROM and
the NOVRAM of each firmware are kept in that directory, in `ours-eeprom.bin`,
`ours-novram.bin`, `original-eeprom.bin` and `original-novram.bin`. All browsers share them:
an instrument starts with what was saved last. A file is written within a second of a change.
Delete the directory's files to start again from the EEPROM image.
With a ROM image (56 KB, your own copy), the original firmware runs next to the new one. Keys,
knob and input signals go to both, so you can switch between the two screens and compare.

Each browser gets an instrument of its own. Without `--listen`, only this computer can
connect. To let others try the firmware on a server, see [docker/README.md](../docker/README.md).

Below the panel you can apply signals. The emulator turns them into what the hardware would
show the CPU, so both firmwares see the same thing:

- **RF input:** frequency, power, and the socket it is applied to. The power meter and the RF
  counter use the socket that is switched to the measuring receiver; `SELECT` changes it. The
  N socket has a 20 dB pad. The BNC input disconnects itself and reports an overload above 1 W.
- **AF input:** level, frequency and SINAD. The audio counter measures the period. The notch is
  fixed at 1 kHz, so other frequencies give a low SINAD.
- **Receiver under test:** instead of the fixed AF signal, a simulated receiver tuned to the
  generator. It gives 12 dB SINAD at a set level, its SINAD rises by 1 or 3 dB per dB from
  there up to 40 dB, and it scatters, the more the weaker the signal. Its tone follows the
  modulation frequency, its level the volume field; without modulation only noise is left. The
  new firmware's generator level drives it, for the original too.
- **Alarm:** the N socket pad reports that it is too hot.

The hardware behind the panel is the [real-time model](#the-real-time-model): a measurement takes its
time, and the generator does what the firmware programs. In one-port duplex and in the self test the
generator reaches the measuring side, so the self test passes with nothing connected. Without a signal
the demodulator is silent.

Some of this is assumed, not measured: the notch's sharpness (second order, Q = 5) and what the section
on the real-time model lists. Modulation of the RF signal, the AF filters and the scope trace are not
simulated. The character shapes are our own, because the character PROM is not part of this project.

## Firmware modules

| Module | What it does |
|---|---|
| `app.c` | The receiver test screen, key handling, mode changes, store and recall |
| `tx.c` | The transmitter test, and the transmitter half of DUPLEX |
| `adc.c` | Starts ADC conversions and knows when they are over |
| `meter.c` | The AF voltmeter, SINAD, S/N, distortion, range switching |
| `level.c` | RF output level: attenuator and fine DAC |
| `response.c` | The frequency response table of the RF generator, kept in the board's flash |
| `ham.c` | Amateur radio bands (the list for the `FREQ` arrows) and S units |
| `sensitivity.c` | The search for the generator level that gives a SINAD or S/N |
| `synth.c` | RF generator frequency |
| `modulation.c` | FM, AM and PM of the RF generator |
| `rfcounter.c` | The RF frequency counter |
| `afcounter.c` | The audio frequency counter |
| `bargraph.c` | Bar charts made of characters |
| `scope.c` | Scope controls and graticule |
| `gpib.c` | GPIB interface and commands, for the GPIB board and the serial port |
| `ar488.c` | The serial port as an AR488 GPIB adapter, see [gpib.md](gpib.md) |
| `readings.c` | The latest text of each reading, for GPIB |
| `help.c` | The HELP menu and parameter pages |
| `version.sh` | Writes the version that HELP shows, during the build |
| `overload.c` | The `REMOVE RF INPUT` warning |
| `service.c` | The calibration data menu |
| `regmenu.c` | The hardware register menu |
| `selftest.c` | The 13 self tests |
| `tones.c` | The TONES menu, sub-audible tone, two tones, calling tones |
| `settings.c` | The format of stored settings |
| `params.c` | Permanent parameters in the EEPROM |
| `screen.c`, `format.c` | The screen buffer and writing characters, formatting numbers |
| `keys.c` | Finding which key is pressed |
| `leds.c` | The modulation and socket LEDs |
| `control.c` | Shared write register at `EE00` |
| `hal.h` | The connection to the hardware |

## How the firmware runs

There are no threads and the firmware does not wait for measurements to finish.
Each measurement is a small state machine that does one step and returns.

A target has to do this:

```c
app_power_on();          /* once, after reset */
for (;;) {
    app_poll();          /* as often as possible */
    /* on a key press:   app_key(code);        */
    /* on knob steps:    app_knob_steps(sum);  */
    screen_flush();      /* once per pass */
}
```

`app_poll` first services GPIB and the serial port. Then it runs one step of the measurement for the current
mode and updates the screen if there is a new reading.

### The screen buffer

The screen memory cannot be read back, and it takes a character every 64 us, so a full redraw of the
1280 characters takes 82 ms. Drawing therefore goes to a copy in `screen.c`. `screen_flush()` sends the
cells that differ from what was sent last. What is erased and written again within one pass of the main
loop (a label under a reverse-field word, a value that has not changed) never reaches the screen, so
a turn of the VARIABLE control rewrites only the characters that really change.

- One call of `screen_flush()` sends for about 0.5 ms and goes on with the next call, so that the
  measurements, which are timed in microseconds, do not wait for a whole new screen. Call it once per pass.
- `screen_flush_all()` sends everything. It runs before a wait of some length (the overload warning),
  before the boot loader (`app_firmware_update`), before drawing stops (`screen_set_output(0)`, GPIB `DS`:
  what is drawn while it is off is lost, as before), and wherever the screen memory is read, such as the
  tests and the browser front panel.
- After power-on the screen memory holds anything. `app_init` and `screen_clear` (and with them GPIB `RS` and
  every change of mode) mark every cell as unknown, so all 1280 characters are sent again.
- Whoever writes the registers `E025` to `E027` by address (GPIB `PO`, the calibration data menu, the register
  menu) calls `screen_register_written`, and the whole screen is sent again, which puts right what was
  written past the copy.

### The VARIABLE control

The board counts the steps in an interrupt. The main loop takes everything that has come in since the
last pass and calls `app_knob_steps` once with the sum, negative for the other direction. The settings
move one step at a time, so limits, the step size (it changes at 530 MHz and 3.2768 kHz) and the DAC steps of the AF
level give what single steps give. Only the hardware is set once, and the screen drawn once. The RF level goes
to its end value in one change, which is lowered, switched and raised in the usual order and so has no peaks. The level pads
may be put in differently from a series of single steps (the hysteresis of the step boundaries), for the same level.
`app_knob(+1 or -1)` is one step. GPIB `RV` counts every step.

There are two ways to press a key:

- `app_key` is a front panel key. It is ignored in the GPIB remote state.
- `app_command_key` is a key sent by a GPIB command. It always works.

## The hardware layer

The firmware only reaches the hardware through `hal.h`:

| Function | Purpose |
|---|---|
| `hal_read(addr)`, `hal_poke(addr, value)` | Access a register or memory byte. `hal_write` in `hal_common.c` calls `hal_poke` and remembers what was written. |
| `hal_screen_wait()` | Wait until the screen memory can be written |
| `hal_delay_ms(ms)`, `hal_delay_us(us)` | Wait, for example after an EEPROM write or for the warning tone |
| `hal_millis()` | Milliseconds since start, for timing calling tones |
| `hal_micros()` | Microseconds since start, for waits that do not block. `hal.h` has the rules: what was just written may still be on its way to the hardware. |
| `hal_serial_read()`, `hal_serial_write()` | The serial port for the GPIB commands. Never wait. A target without one returns -1 and takes everything. |
| `hal_serial_session()` | 0 while the serial port is closed, otherwise a number that changes each time a program opens it |
| `hal_debug_output(on)` | Debug messages on the serial port on or off (GPIB `DG`) |
| `hal_store_read()`, `hal_store_write()` | A store of 4 KB for data of this one instrument that has no place in the EEPROM: the frequency response table. On the RP2350 the last sector of the flash; a target without one reads `FF` and refuses to write. |

To move to new hardware, write these functions for it. Register addresses stay the same
because the firmware uses the instrument's own memory map.

`fw/hal_screen.c` holds `hal_screen_wait` for the targets on the instrument's bus.

| Target | Status |
|---|---|
| `fw/host/test_fw.c` | Runs the firmware against the emulator's hardware model |
| `fw/target_rp2350/` | An RP2354B board in the 8085 socket ([specification](../hardware/PicoCPU/SPEC.md)). Runs in the instrument |
| `fw/target8085/` | Only measures code size |

On the RP2350 a PIO state machine (`bus.pio`) makes the 8085's bus cycles. The main loop
also watches the key-pressed line (RST 6.5) and passes it to `keys_poll`, which returns a key that counts and calls no wait of its own; `main` hands it to `app_key`. `keys_read`, which waits 40 ms, is only for the keys held at power-on.
An interrupt on RST 7.5 counts knob steps, with SID as the direction, and the main loop passes
them to `app_knob`. The calibration data in the EEPROM can be written from the calibration data menu
and over GPIB, as in the original. With the build option `HAL_PROTECT_EEPROM` (off by default),
`hal_poke` refuses that, and only stored settings, parameters and user-defined tones can be written;
`fw/nonvolatile.h` has the list. The bus test always refuses it.

## Building and testing

```
cd emu && make        # the emulator
cd fw  && make        # builds build/test_fw, see below
```

The firmware does not need the original ROM. Its RF level table, `fw/level_table.h`, was measured
on an instrument with `tools/level_table_from_sweep.py` from the data in `tools/level_sweep_300MHz.csv`,
with the level of the original firmware on that instrument as the reference (-0.6 dBm at a setting of 0 dBm).
You only need your own copy of the ROM to compare against the original in the emulator.

`build/test_fw` has several modes. The most useful for comparing is:

```
build/test_fw script EEPROM_FILE [SETTINGS_FILE] < script
```

It reads the same script commands as the emulator (see the top of `emu/main.c`) and gives
the same output. Run a script on both and compare:

```
key 7 1            # press a key: row, column
run 12000000       # let it run for this many CPU T-states, 0.4 us each
peek E017          # print a register
rawscreen 0 31     # print screen rows as character codes
```

Screens and register values should match, apart from the differences in
[deviations.md](deviations.md). Some registers change during a measurement cycle, so compare
those over several samples.

With `LEVEL_TRACE=1` in the environment, the script mode also prints each write to the attenuator,
the fine level DAC and the 10 dB pad, and each wait, in the order the firmware makes them. The
emulator's `--trace FILE` gives the I/O writes of the original firmware with their cycle counts,
`TRACE=FILE` in the environment those of the new one in the script mode.

`emu/run_scenarios.sh` plays the stored key sequences in `emu/scenarios`.

For the RP2350 you need the Pico SDK (2.3.0 or later), with `PICO_SDK_PATH` pointing to it:

```
cd fw/target_rp2350
cmake -B build -DPICO_BOARD=marconi2955_cpu      # or pimoroni_pico_plus2_rp2350 for a bus test
cmake --build build                              # build/marconi2955.uf2, build/bustest.uf2
```

The firmware's USB serial port takes the GPIB commands, as an AR488 adapter would pass them
(see [gpib.md](gpib.md)). Debug messages are off at start, since they would come between the
replies; `DG1` switches them on. They start with `# `. `target_rp2350/serial.c` reads and
writes the port through the SDK's stdio without changing any byte, and writes only as much as
the USB buffer holds, so that a program that stops reading cannot stop the instrument.

`bustest` is a small monitor on the USB serial port: it reads, dumps and writes single bus
addresses and repeats a pattern of bus cycles for a logic analyzer. It refuses to write the
calibration data in the EEPROM, as the firmware does, but not the stored settings.

The BOOTSEL button cannot be reached with the board in the instrument. A running firmware
(either program) reboots into the boot loader over USB instead:

```
picotool load -f -x build/marconi2955.uf2       # reboot into the boot loader, load, start
```

Setting the board's USB serial port to 1200 baud does the same; the board then appears as a
USB drive that takes the `.uf2` file. Pick the port by its name in `/dev/serial/by-id/`, since
other USB serial devices may react to 1200 baud too. `picotool reboot -f` restarts the firmware,
which first sets the RF generator to its lowest level (`app_silence`).
Holding HOLD DISPLAY while switching on the instrument also enters the boot loader, for a
firmware that does not answer over USB (`app_power_on`, through `hal_boot_loader`).

Each image carries a SHA-256 hash (`pico_hash_binary`), and the boot ROM of the RP2350 checks it at
every start. If an update was cut short, or a byte in the flash is wrong, the program does not start
and the board waits in the boot loader for the next `picotool load`. Both were tried in the
instrument. Older images without a hash still start.

If the firmware hangs, the watchdog of the chip starts it again after 8 s (`HAL_HANG_MS`). Until
then the RF generator keeps its level. The main loop gives a sign of life in each pass, and a GPIB
line before each of its commands (`hal_alive`), so nothing in between may take that long; the host
tests allow half of it. After such a restart the instrument has the default settings, also with
`STORE FUNCTION` set to `RECALL`, as the settings of before may be what the firmware hung on. A
notice in the receiver test says what happened. The watchdog does not run in the boot loader or
while the board waits for the instrument to be switched on.

The SDK would reboot inside the USB interrupt, at any point of the main loop. `reboot.c` takes
over its reset interface and the 1200 baud check: the interrupt only notes the request, and the
main loop acts on it between two steps. Before the boot loader, `app_firmware_update` sets the
RF generator to its lowest level (the instrument has no RF off switch; the socket selection
stays, as it also routes a transmitter's power), switches the modulation and the AF generator
off and puts a notice on the screen. Then the firmware lets the queued bus cycles finish and
switches the level translators off. The screen keeps the notice; the GPIB board stays in reset
and nothing reads the keys. If the main loop has not acted within 2 s, the reboot happens
anyway, without these steps. Until the main loop runs, and in `bustest`, requests act at once.

The frequency response table lives in the last 4 KB sector of the flash. The firmware's flash region ends
before it (`CMakeLists.txt`), so the link fails if the program would grow into it, and `picotool load` erases
only the sectors that the new image covers, so the table stays (it also skips the dummy block that the
SDK puts at `0x10FFFF00` of each `.uf2` for erratum RP2350-E10). `target_rp2350/store.c` erases and writes
that sector only for the GPIB commands `FW` and `FE`. Meanwhile the processor cannot run from flash: with
interrupts off, the firmware stands still for about 50 ms (at worst about 0.5 s), the bus to the
instrument is idle after its queued cycles, USB is answered with NAK, and a knob step or the reset line
waits in its latched GPIO interrupt. With `DG1` the firmware reports how long it stood.

## Making a release

A tag makes a release. GitHub then tests and builds the firmware (`.github/workflows/release.yml`), offers the image on
the releases page. The update page finds it there within a quarter of an hour.

1. Add a section `## 1.1.N` to `CHANGELOG.md`; it becomes the text of the release. N counts the commits since 1.0
   (`fw/version.sh`), so it is one more than `sh fw/version.sh` prints before the commit.
2. Commit and push to `main`.
3. `git tag "v$(sh fw/version.sh)"` and `git push origin "v$(sh fw/version.sh)"`.

A tag that does not fit the version, or a version without a section, makes no release. `tools/build_release.sh DIR` does
the same build locally. With the same versions of the SDK and the compiler, two builds of a commit differ only in the
date and the hash over it.

An image is named `marconi<model>_<version>.uf2`. Images for other models, such as a `marconi2955R_1.2.0.uf2`, go into
the same release; the update page then offers the models it finds.

## The update page

`web/` is a static page without any library: <https://m2955flash.dk3jf.de/>. It needs a browser based on
Chromium, as others have no WebUSB and WebSerial.

| File | What it does |
|---|---|
| `picoboot.js` | Reads and writes the flash through the PICOBOOT interface of the RP2350's boot loader, over WebUSB, as `picotool` does |
| `uf2.js` | Takes a `.uf2` file apart and finds the version in a flash image |
| `instrument.js` | Reads EEPROM and NOVRAM over WebSerial, through the board's USB port or an AR488, in the way of `tools/eeprom_backup.py`; sets the port to 1200 baud for the boot loader |
| `app.js` | The buttons |

The page erases only the sectors that the firmware covers, so the frequency response table stays, and reads everything
back before it restarts the board. It refuses an RP2350 in the small package, which cannot be a PicoCPU. It never writes
to the instrument's memory.

`tools/build_update_site.py DIR` puts the page together with the images of all releases, since a page may not read them
from GitHub's download server. The web server does this every 15 minutes with what is on `main`, so a push to `web/`
goes live too. `web/server/` has what it needs: the script, a systemd service and timer, and a site for Caddy.
`node --test web/test/*.test.mjs` tests the modules against stand-ins for the boot loader and the instrument.

To try the page locally, run `tools/build_update_site.py /tmp/site` and `python3 -m http.server -d /tmp/site`, then open
<http://localhost:8000/>. USB works only on `localhost` and over HTTPS.

## The real-time model

In these comparisons the emulated hardware finishes everything at once. That hides one kind of
fault completely: the RP2350 board is much faster than the 8085, so a firmware that forgets to wait
for the hardware passes every test and then fails in the instrument. The real-time model,
`emu/realtime.c`, lets the hardware take its time, and makes the generator and the measuring
receiver follow what the firmware really programmed. It is off by default, so that the older
comparisons stay as they are. The browser front panel always uses it.

| Part | What the model does |
|---|---|
| ADC | A conversion takes 0.29 ms and converts what was there at its start. Another start before the end aborts it, and the result of the conversion before stays. |
| `EE00` bit 2 | Set 65 ms after the last access to `E030`-`E03F`. |
| Voltmeter | Gets what `E03E` bits 5-4 and `E03D` bits 1-0 connect. The RMS converter settles with a time constant of 5.9 ms. The peak detectors rise within milliseconds and fall with a time constant of 0.89 s, so that a reading soon after a larger one is too high. `E03E` bit 0 disconnects them. A change of the source gives a jump that dies away with 3 ms. |
| RF counter | Counter 2 of the Am9513 makes the gate, with a clock of 10 kHz. The gate opens two or three clocks after the start, and until then the status still says "done". A start while the counter runs sets its sequence back; during the overflow that opens the gate, this ends with the gate open for good. Digit F clears the count. |
| RF generator, `E001` | Two FIFOs with random contents at power-on, and dividers that fetch seven digits from each after an enable, paced by a 5 kHz clock. The frequency comes from the digits that arrived. If they are no frequency, the oscillator stands at its upper stop. |
| AF generator | Its PLL needs seven words after power-on (`E010`, taken over by `E017` bit 2), else every frequency is wrong. |
| Measuring receiver | Its oscillator follows the words for its PLL (`E005`, taken over by `E006` bit 0). Modulation and power appear only with an IF near 110 kHz and enough signal; otherwise there is noise, and no power. The oscillator is slow: for 0.6 s per MHz of its change the IF is away, then it swings for some tenths of a second, during which the power comes and goes and the demodulator gives bursts. |
| 20 dB pad, `E006` bit 3 | It takes the signal from the RF counter and the receiver too. Without it, the counter needs about 5 mW at the N socket. With less it counts twice the frequency, as an example of a wrong number that repeats, and with almost nothing it counts nothing. |
| AF counter | Gets what `E03D` bits 7-6 connect. Counter 3 runs through 1, 2, 3 after every edge. Without edges it stands at 2. Ten periods above about 900 Hz, as measured; after a pause the divider starts somewhere in its ten, sometimes with a short part first. After the end of a signal the filters give one more edge 2 to 40 ms later. A step of the trigger gain (`E03E` bits 6, 3 and 1) adds an edge, as seen on the instrument: bit 1 also belongs to the voltmeter's range. |
| Keys | The latch behind RST 6.5 with the 470 Ω and 4.7 µF in front of it: it takes a key 1 ms after the contact closed, and another only once the contact has been open for 2 ms. Several keys at once, contacts that bounce. A scan of two keys at once reads as `KEYS_MULTIPLE` and counts as neither a press nor a release. |

With the splitter for one-port duplex (`E017` bit 3 clear) the generator reaches the measuring side.
That is how the self test measures it, so it needs no signal from outside. After a change of frequency
the generator drifts into place for about 3 s, so a count that ends earlier is wrong.

Assumed, not measured: the width of the IF, the levels that the counter and the receiver need, the
noise without a signal (peaks of up to 18 kHz deviation unless a script changes it; the instrument
measured is silent there), the loss between generator and receiver in the self test, 8 us for a line
of the divider chain, 5 ms for the rise of the peak detectors, the shape of the jump they get after
a change of the source, how the oscillator of the receiver swings, where an oscillator without lock
stops, and the frequencies at which the AF counter changes its clock. Left out are the audio
filters, the lock times of the other PLLs and the time the EEPROM needs for a write.

### Time

A T-state of the 8085 is 0.4 us, because it halves its 5 MHz clock. The original firmware runs in
its own time. In `test_fw`, with the model on, a bus access takes 3.6 us as on the RP2350 board, a
write returns while up to three accesses still wait for the bus, and the waits of `hal.h` take as
long as they say. Without the model, accesses and waits take no time there, and every pass of the
main loop 0.4 ms. In the browser front panel an access takes 3.6 us, and a pass of the main loop 0.4 ms
on top of its accesses.

### Scripts

`realtime 1` switches the model on, in `emu2955 --script` and in `test_fw script` alike. It must
come before the first `run`, so that the model sees what the firmware writes at power-on. For
example:

```
realtime 1
ideal
run 10000000
# 20 mW at the N socket with 3 kHz FM, 1 kHz tone, then the TX key
rfin 145500000 20 0 3 1000
key 0 0
run 12500000
expect 2 TX FREQ : 145.50000MHz
expect 4 POWER: 20.0mW +-0.2
state
expect state receiver: tuned
```

`state` prints what the hardware makes of the registers: the generator's frequency from the digits
in its dividers, the receiver's IF, the gate and how often it was started while it was running, and
the conversions that were aborted or read too early. `expect` looks for a text in a screen row, or
in the lines of `state`; a number may have a tolerance. The text has 20 ms to appear, because the
firmware may be drawing the row at that moment. When an expectation fails, the program returns an
error at the end. `noise`, `receiver`, `counter2` and `bounce` set the noise, a receiver under test
at AF INPUT, the state of the RF counter's gate and the bounce of the keys. The top of `emu/main.c`
describes all commands.

The scenarios in `emu/scenarios/realtime` check themselves this way:

| Scenario | What it does |
|---|---|
| `generator.scn` | Changes the generator's frequency by digits, by the arrow keys and fast with the knob |
| `keys.scn` | Types frequencies with contacts that bounce for 10 and 20 ms |
| `rx_sinad.scn` | SINAD from 6 to 40 dB, and S/N |
| `selftest.scn` | The whole self test |
| `tx_power_on.scn` | Transmitter test after power-on: no signal, then 0.1 mW to 50 W |
| `tx_after_selftest.scn` | Transmitter test after a self test |
| `tx_fm.scn` | Transmitter test with FM switched on, and with strong noise before |
| `tx_tones.scn` | Receives five CCIR tones of 70 ms, then of 40 ms |
| `duplex.scn` | Measures a receiver and a transmitter in turn, with two sockets and with one |
| `duplex_steps.scn` | DUPLEX with a different tone on each side and steps of the receiver's level, then the modulation switch of each test |
| `duplex_recall.scn` | DUPLEX after `RECALL` of an audio test with a typed transmitter frequency |
| `pd_emf.scn` | Changes between PD and EMF in every test, by key and over GPIB |

```
emu/build/emu2955 --rom ROM_FILE --script emu/scenarios/realtime/tx_fm.scn
fw/build/test_fw script - < emu/scenarios/realtime/tx_fm.scn      # "-": no EEPROM image
```

The new firmware passes all of them with ten seeds each (`realtime 1 SEED`). The original has one
outlier, `tx_tones.scn` with seed 8.

### Tests

`test_fw` without arguments also tests the model itself, register by register. Tests of the firmware
in `fw/host/test_fw.c` use these functions:

| Function | Purpose |
|---|---|
| `power_on_realtime(seed)` | Switches the instrument on with the model. The seed varies what is random at power-on. |
| `run_us(us)` | Runs the main loop for that many microseconds, at the speed of the board |
| `machine_press_key(&m, row, col, ticks(us))` | Holds a key for that long |
| `machine_get_state(&m, &state)` | The values that `state` prints |
| `end_realtime()` | Back to the hardware that finishes at once, for the tests that follow |

The main loop of `test_fw` calls `screen_flush()` once per pass, as the board does. Reading the screen
of the machine (`machine_print_screen`, `m.screen`) first needs `screen_flush_all()`; the tests do this
in their helpers. `knob_pending` takes the knob steps that a test wants to arrive during a run.

## Where to read next

- [principles-of-operation.md](principles-of-operation.md): how each function works
- [hardware-spec.md](hardware-spec.md): registers and memory
- [data-formats.md](data-formats.md): stored data
- [gpib.md](gpib.md): remote control
- [deviations.md](deviations.md): differences, missing parts and test status
