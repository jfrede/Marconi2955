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

Some of this is assumed, not measured: the counter's minimum signal (1 mW at the N socket,
10 uW at BNC), the audio counter's clock choice, the notch's sharpness (second order, Q = 5),
and that the RF counter's gate stays open while no signal arrives. Modulation of the RF
signal, the AF filters and the scope trace are not simulated. The character shapes are our
own, because the character PROM is not part of this project.

## Firmware modules

| Module | What it does |
|---|---|
| `app.c` | The receiver test screen, key handling, mode changes, store and recall |
| `tx.c` | The transmitter test, and the transmitter half of DUPLEX |
| `meter.c` | The AF voltmeter, SINAD, S/N, distortion, range switching |
| `level.c` | RF output level: attenuator and fine DAC |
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
| `overload.c` | The `REMOVE RF INPUT` warning |
| `service.c` | The calibration data menu |
| `regmenu.c` | The hardware register menu |
| `selftest.c` | The 13 self tests |
| `tones.c` | The TONES menu, sub-audible tone, two tones, calling tones |
| `settings.c` | The format of stored settings |
| `params.c` | Permanent parameters in the EEPROM |
| `screen.c`, `format.c` | Writing characters and formatting numbers |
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
    /* on a knob step:   app_knob(+1 or -1);   */
}
```

`app_poll` first services GPIB and the serial port. Then it runs one step of the measurement for the current
mode and updates the screen if there is a new reading.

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
| `hal_serial_read()`, `hal_serial_write()` | The serial port for the GPIB commands. Never wait. A target without one returns -1 and takes everything. |
| `hal_serial_session()` | 0 while the serial port is closed, otherwise a number that changes each time a program opens it |
| `hal_debug_output(on)` | Debug messages on the serial port on or off (GPIB `DG`) |

To move to new hardware, write these functions for it. Register addresses stay the same
because the firmware uses the instrument's own memory map.

`fw/hal_screen.c` holds `hal_screen_wait` for the targets on the instrument's bus.

| Target | Status |
|---|---|
| `fw/host/test_fw.c` | Runs the firmware against the emulator's hardware model |
| `fw/target_rp2350/` | An RP2354B board in the 8085 socket ([specification](../hardware/PikoCPU/SPEC.md)). Builds, not yet run on hardware |
| `fw/target8085/` | Only measures code size |

On the RP2350 a PIO state machine (`bus.pio`) makes the 8085's bus cycles. The main loop
also watches the key-pressed line (RST 6.5) and calls `keys_read`, `app_key` and `keys_rearm`.
An interrupt on RST 7.5 counts knob steps, with SID as the direction, and the main loop passes
them to `app_knob`. While a new board is brought up, `hal_poke` refuses writes to the EEPROM and
the NOVRAM (build option `HAL_PROTECT_EEPROM`, on by default).

## Building and testing

```
cd emu && make        # the emulator
cd fw  && make        # builds build/test_fw, see below
```

The firmware does not need the original ROM. Its RF level table, `fw/level_table.h`, was measured
on an instrument with `tools/level_table_from_sweep.py` from the data in `tools/level_sweep_300MHz.csv`.
You only need your own copy of the ROM to compare against the original in the emulator.

`build/test_fw` has several modes. The most useful for comparing is:

```
build/test_fw script EEPROM_FILE [SETTINGS_FILE] < script
```

It reads the same script commands as the emulator (see the top of `emu/main.c`) and gives
the same output. Run a script on both and compare:

```
key 7 1            # press a key: row, column
run 12000000       # let it run for this many CPU cycles
peek E017          # print a register
rawscreen 0 31     # print screen rows as character codes
```

Screens and register values should match, apart from the differences in
[deviations.md](deviations.md). Some registers change during a measurement cycle, so compare
those over several samples.

With `LEVEL_TRACE=1` in the environment, the script mode also prints each write to the attenuator,
the fine level DAC and the 10 dB pad, and each wait, in the order the firmware makes them. The
emulator's `--trace FILE` gives the writes of the original firmware with their cycle counts.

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
addresses and repeats a pattern of bus cycles for a logic analyzer.

The BOOTSEL button cannot be reached with the board in the instrument. A running firmware
(either program) reboots into the boot loader over USB instead:

```
picotool load -f -x build/marconi2955.uf2       # reboot into the boot loader, load, start
```

Setting the board's USB serial port to 1200 baud does the same; the board then appears as a
USB drive that takes the `.uf2` file. Pick the port by its name in `/dev/serial/by-id/`, since
other USB serial devices may react to 1200 baud too. `picotool reboot -f` restarts the firmware.
Holding HOLD DISPLAY while switching on the instrument also enters the boot loader, for a
firmware that does not answer over USB (`app_power_on`, through `hal_boot_loader`).

The SDK would reboot inside the USB interrupt, at any point of the main loop. `reboot.c` takes
over its reset interface and the 1200 baud check: the interrupt only notes the request, and the
main loop acts on it between two steps. Before the boot loader, `app_firmware_update` sets the
RF generator to its lowest level (the instrument has no RF off switch; the socket selection
stays, as it also routes a transmitter's power), switches the modulation and the AF generator
off and puts a notice on the screen. Then the firmware lets the queued bus cycles finish and
switches the level translators off. The screen keeps the notice; the GPIB board stays in reset
and nothing reads the keys. If the main loop has not acted within 2 s, the reboot happens
anyway, without these steps. Until the main loop runs, and in `bustest`, requests act at once.

## Where to read next

- [principles-of-operation.md](principles-of-operation.md): how each function works
- [hardware-spec.md](hardware-spec.md): registers and memory
- [data-formats.md](data-formats.md): stored data
- [gpib.md](gpib.md): remote control
- [deviations.md](deviations.md): differences, missing parts and test status
