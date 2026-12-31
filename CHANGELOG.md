# Changelog

Each section is the text of the release on GitHub, see "Making a release" in
[docs/architecture.md](docs/architecture.md).

## 1.1.12

How to install it is in the [README](https://github.com/jfrede/Marconi2955#readme). An update leaves the calibration data
and the stored settings as they are. Without a value for the pad, see below, the instrument works as with 1.1.7.

### New

- **The pad of the N socket can be calibrated.** The RF generator took it for exactly 20 dB, as the original does, so one
  level calibration could not fit both sockets. Its real loss can now be stored in the EEPROM (`F694`), and the generator
  makes up for the difference at the N socket and in one-port DUPLEX. The power meter stays as it is. See
  [principles-of-operation.md](https://github.com/jfrede/Marconi2955/blob/main/docs/principles-of-operation.md).
- `tools/calibrate_level.py pad` measures that loss with a spectrum analyser and stores it. The tool also measures low
  levels and the frequency response more reliably.

## 1.1.7

Nearly all functions have been checked in a real instrument by now, among them the SSB test, the sensitivity search and
the tones. What is still open is in
[deviations.md](https://github.com/jfrede/Marconi2955/blob/main/docs/deviations.md#test-status).

How to install it is in the [README](https://github.com/jfrede/Marconi2955#readme). An update leaves the calibration data
and the stored settings as they are.

### New

- **The receiver sensitivity search starts over GPIB too:** `SN12` searches for the generator level that gives 12 dB SINAD
  or S/N, and `RD41` tells how far the search is. See
  [gpib.md](https://github.com/jfrede/Marconi2955/blob/main/docs/gpib.md#sensitivity-search).
- The register menu says which keys change the page.

## 1.1.3

The first release of the open firmware for the Marconi 2955. It runs on the
[PicoCPU](https://github.com/jfrede/Marconi2955/tree/main/hardware/PicoCPU), a small board that takes the place of the
8085 processor, and does the job of the original firmware. The original ROMs stay in the instrument: with the 8085 back
in its socket, it runs the original firmware again.

**Install it** with the [update page](https://m2955flash.dk3jf.de/) (Chrome or Edge), or copy the `.uf2` file
below onto the USB drive that the board shows in its boot loader. **Save the calibration data of your instrument
first**; the update page does that too.

What follows is new compared to the original firmware.

### New functions

- **SSB receiver test:** press AM again for USB and LSB. The transmitter test shows the carrier frequency of an SSB
  transmitter.
- **Receiver sensitivity search:** type a SINAD or S/N target, and the firmware finds the generator level for it.
- **FM, AM and PM keys** set a usual test modulation at once in the receiver test and in DUPLEX.
- **Amateur bands and S units:** without a step size, the FREQ arrows go from band to band and the LEVEL arrows from S
  step to S step.
- **External attenuators** can be entered for each RF socket. Level, limits and power reading take them into account.
  The attenuator at the AF generator can have any value up to 30 dB.
- **Power-on with the last settings**, if you choose so (`STORE FUNCTION`, `RECALL`).
- **The overload warning** also says which input is the likely cause.
- **RF level correction over frequency** from a table measured on your own instrument. The original calibrates the level
  at one frequency only.
- **GPIB over USB:** the board's USB port acts as an AR488 GPIB adapter with the instrument behind it, so existing
  programs work without an adapter.
- **AF levels below 1 mV** can be typed and shown in microvolts.

### Better than the original

- Readings are rounded correctly, not cut off, and AM of 0 % is exactly 0.
- After a change of test, a field stays empty until there is a reading. The original goes on with old or wrong values for
  up to several seconds.
- Without audio, SINAD, S/N and distortion show `NO SIGNAL`. The original shows 20 to 26 dB.
- A transmitter is followed after two readings of the counter that agree, not after three.
- Received tones of 25 ms are decoded more reliably.
- The level is always lowered first when attenuators or sockets switch, so no level peak reaches the device under test.
- Short key presses count, and the value stops when the VARIABLE knob stops.
- The tone in the loudspeaker stays even beside a poor SINAD.
- STORE writes only what changed, which is faster and spares the EEPROM. A STORE that was cut short is noticed.
- `RX=TX FREQ` fetches the frequency from the other test, in both directions.
- The self test shows the measured value and the deviation, and GPIB can read the results (`RD40`).
- Faults no longer stop everything: the firmware frees a blocked GPIB bus, goes on without the screen's line sync, and
  starts again if it hangs.
- Firmware updates over USB. A board with an incomplete firmware waits in its boot loader for the next try.

### Not included

- RF directional power head and psophometric filter
- EIA tones
- A few GPIB commands, see [gpib.md](https://github.com/jfrede/Marconi2955/blob/main/docs/gpib.md#not-done-yet)

### Good to know

The firmware has run in one real instrument since 20 December 2026. Some functions have been checked in the emulator only.
All differences and the state of the tests are in
[deviations.md](https://github.com/jfrede/Marconi2955/blob/main/docs/deviations.md).
