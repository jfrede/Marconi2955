# Hardware

Add-on boards for the Marconi 2955, as KiCad projects. Each folder in this table has a zip file with
the Gerber and drill files, which can be uploaded to a board maker such as JLCPCB or PCBWay as it is.

| Folder | Board |
|---|---|
| `step-attenuator/` | Solid-state replacement for the coarse step attenuator, first version. V1.3 leaks above 200 MHz, and v1.5 has the same planes but was never built. Build v2.0 instead |
| `step-attenuator-v2/` | Redesign of the step attenuator without a +5 V plane, with a milled lid that shields each stage (v2.0, built and tested; see its SPEC.md) |
| `om345-replacement/` | Replacement for the OM345 hybrid amplifier, using a MAR-7SM+ or a MAR-2SM+ |
| `om345-testrig/` | Test fixture for measuring an OM345 or a replacement board |
| `10mhz-to-1mhz/` | Converts a 10 MHz reference signal to 1 MHz |
| `10mhz-to-1mhz-v2/` | Redesign of the converter with SMD parts and a single 5 V supply (v2.0, built and tested; see its SPEC.md) |
| `PicoCPU/` | PicoCPU: RP2354B board for the 8085 socket, runs the new firmware (v1.0, built, in use in the instrument; see its SPEC.md) |

## Future ideas

Only described so far. Nothing here is drawn or built, so there are no KiCad or Gerber files.

- `lan-module/`: Ethernet in place of the GPIB board. The instrument sees the GPIB chip it knows, and
  programs reach it over the network with VXI-11 or a plain TCP socket. See
  [lan-module/SPEC.md](lan-module/SPEC.md).

## Pictures

### Step attenuator

![Step attenuator V2.0 fitted in the instrument, seen from the back with the two SMA jacks](step-attenuator-v2/pictures/fitted.jpg)
![Component side of a V2.0 board, with the milled lid behind it](step-attenuator-v2/pictures/board_and_lid.jpg)

The pictures show V2.0, built and tested. Its lid is milled from aluminum and gives each 20 dB stage
a chamber of its own. The orange parts are 3D-printed grips for the SMA nuts.

![Attenuation at 100 dB from 50 to 1400 MHz, V2.0 and V1.3](step-attenuator-v2/pictures/attenuation_100dB.png)

Attenuation in dB, against the 0 dB position:

| Step | 0.4 MHz | 7 MHz | 53 MHz | 145 MHz | 303 MHz | 435 MHz | 671 MHz | 803 MHz | 1003 MHz |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 20 dB | 19.3 | 19.4 | 19.5 | 19.4 | 19.4 | 19.4 | 19.6 | 19.4 | 20.0 |
| 40 dB | 39.5 | 39.7 | 40.1 | 39.7 | 39.6 | 39.9 | 40.0 | 40.0 | 40.5 |
| 60 dB | 59.1 | 59.3 | 59.4 | 59.1 | 58.9 | 59.2 | 59.5 | 59.6 | 60.2 |
| 80 dB | 78.7 | 79.0 | 79.2 | 78.8 | 78.7 | 78.8 | 79.2 | 79.2 | 80.2 |
| 100 dB | 98.2 | 98.5 | 98.6 | 98.2 | 98.1 | 98.2 | 98.3 | 98.8 | 99.7 |
| 100 dB, V1.3 | | | 98.8 | 98.3 | 91.1 | 88.2 | 67.6 | 78.5 | 81.1 |

- Each step is flat within 0.7 dB up to 800 MHz and within 1.6 dB up to 1 GHz.
- The 100 dB step is within 0.5 dB of the 20 dB and the 80 dB step added, so hardly any signal
  bypasses the stages. On V1.3 it does above 200 MHz: at 684 MHz only 66 dB are left.
- With all pads off the board loses 2.5 dB at 50 MHz and 5.6 dB at 1 GHz, about as much as V1.3.
- The steps are up to 1.9 dB below their nominal value. Calibrate the level after fitting the board,
  see `tools/calibrate_level.py` in [docs/gpib.md](../docs/gpib.md).

How it was measured: in the instrument, which selected the steps, with the lid closed. The tracking
generator of a spectrum analyzer fed IN with 0 dBm, and the analyzer measured OUT.

Assembly, tests and all details: [step-attenuator-v2/SPEC.md](step-attenuator-v2/SPEC.md).

### Step attenuator, first version

![Step attenuator, 3D view from KiCad](step-attenuator/pictures/board_CAD.png)
![Step attenuator, 3D view of the back with the SMA jacks](step-attenuator/pictures/board_CAD_back.png)
![Step attenuator board](step-attenuator/pictures/board_real.jpg)
![Step attenuator fitted in the instrument](step-attenuator/pictures/assembled.jpg)

The photos show a V1.3 board. The design files and the 3D views are V1.5, which was never built. For
a new board take V2.0.

Fit the SMA jacks J1 and J2 on the back of the board and all other parts on the front.

Order the board with 4 layers, 1.6 mm thick, and the JLCPCB stackup JLC04161H-3313 (0.0994 mm
prepreg) or an equivalent one. The 50 ohm traces are designed for it. With the common 7628 stackup
they come out at about 65 ohm.

### OM345 replacement

![Original OM345 (left) and the replacement board with a MAR-7SM+ (right)](om345-replacement/pictures/original_vs_replacement.jpg)
![Two replacement boards fitted in the instrument](om345-replacement/pictures/fitted.jpg)
![Gain from 1 MHz to 1 GHz of three replacement boards and two original OM345 modules](om345-replacement/pictures/response.png)

The bias resistor R1 sets the MMIC's current from the instrument's +12 V: 340 ohm for a
MAR-7SM+, 261 ohm for a MAR-2SM+. The bias choke L1, marked CHK on the board, is a 100 nH
wirewound inductor, Delta Electronics 0805CT-101EGTS. A 1k ferrite bead in 0805 fits the
same pads and works as well; the measurements below compare the two.

Gain in dB, measured in the test fixture (`om345-testrig/`) with the tracking generator of a
spectrum analyzer:

| Board | 10 MHz | 100 MHz | 300 MHz | 500 MHz | 800 MHz | 900 MHz | 1 GHz |
|---|---:|---:|---:|---:|---:|---:|---:|
| Replacement, MAR-7SM+, 100 nH, four boards | 13.8 | 13.7 to 13.8 | 13.4 to 13.5 | 12.4 to 12.7 | 14.0 to 14.1 | 13.9 to 14.0 | 13.8 to 13.9 |
| Replacement, MAR-7SM+, 1k ferrite bead | 13.8 | 14.2 | 13.6 | 12.4 | 13.5 | 13.1 | 13.2 |
| Replacement, MAR-2SM+, 100 nH | 12.8 | 12.8 | 12.8 | 12.2 | 13.7 | 13.7 | 13.6 |
| Original OM345, sample 1 | 12.6 | 12.7 | 12.7 | 12.1 | 13.4 | 11.7 | 7.6 |
| Original OM345, sample 2 | 12.5 | 12.6 | 12.6 | 12.0 | 13.4 | 12.3 | 9.7 |

- Up to 800 MHz the MAR-2SM+ board matches the original within 0.2 dB, and the MAR-7SM+ board
  has about 1 dB more gain.
- The OM345 is specified up to 800 MHz and falls off above it. The instrument uses it up to
  1 GHz, where the replacement has 4 to 6 dB more gain.
- The ferrite bead gives up to 0.4 dB more gain between 40 and 300 MHz and up to 0.8 dB less
  above 800 MHz than the inductor. The 340 ohm bias resistor alone costs about 0.6 dB, so no
  choke can gain more than that.
- The dip around 550 MHz and the peaks near 800 and 950 MHz are the same on all boards,
  including the originals, so they come from the test fixture.

How it was measured: a 10 dB attenuator sits in front of the fixture's input, as there is a pad in
front of the OM345 in the instrument. Without it, a MAR-7SM+ board measured about 6 dB low,
independent of the level. The reference is a replacement board with a 0 ohm resistor in place of
the MMIC, measured in the same set-up, so the attenuator, the fixture and the cables cancel. Below
about 1 MHz this reference does not hold: the fixture's 10 nF coupling capacitors act differently
with the 0 ohm board than with an amplifier.

![Noise figure from 15 MHz to 995 MHz of two replacement boards and two original OM345 modules](om345-replacement/pictures/noise_figure.png)

Noise figure in dB, measured in the same test fixture:

| Board | 75 MHz | 125 MHz | 165 MHz | 255 MHz | 305 MHz | 355 MHz | 405 MHz | 455 MHz | Mean |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Replacement, MAR-7SM+, 100 nH | 3.0 | 2.8 | 3.0 | 2.6 | 2.8 | 3.5 | 3.0 | 3.3 | 3.0 |
| Replacement, MAR-2SM+, 100 nH | 3.3 | 3.1 | 3.3 | 2.7 | 3.1 | 3.6 | 3.1 | 3.2 | 3.2 |
| Original OM345, sample 1 | 3.5 | 4.1 | 4.2 | 3.8 | 4.3 | 4.3 | 4.2 | 4.7 | 4.1 |
| Original OM345, sample 2 | 3.2 | 3.8 | 4.1 | 3.6 | 4.3 | 4.2 | 4.3 | 4.7 | 4.0 |

- From 75 to 455 MHz both replacements are about 1 dB quieter than the original. The difference
  between the MAR-7SM+ and the MAR-2SM+ is within the measurement error.
- None of the boards oscillates up to 1.5 GHz, the limit of the analyzer.
- The boards compare to about 0.3 dB. The absolute values can be off by up to about 1 dB, by the
  same amount for all boards.
- From 500 to 860 MHz the values are too high, because the open fixture picks up TV and mobile
  phone signals. At 995 MHz they do not repeat well: the MAR-2SM+ board read 3.3 dB and later
  3.9 dB.

How it was measured: the fixture's input is terminated with 50 ohm, without the attenuator, and
its output goes to the spectrum analyzer with the preamplifier on and 0 dB attenuation. The noise
of the analyzer, measured with the 0 ohm board in the fixture, is subtracted, and the gain comes
from the measurement above. All four boards were measured one after the other in the same set-up.
Points disturbed by interference (25, 35, 55, 555 and 855 MHz) are left out.

### 10 MHz to 1 MHz converter

![10 MHz to 1 MHz converter v2.0 fitted in the instrument, on its 3D-printed carrier](10mhz-to-1mhz-v2/pictures/fitted.jpg)

The picture shows the second version, built and tested, on its 3D-printed carrier. It uses a
TLV3501 comparator and a 74HC390 and runs from +5 V alone. The first version, with through-hole
parts, uses a 74LS90, a 2N2369 and a BC308B and needs -12 V besides +5 V; its picture is in
[10mhz-to-1mhz/pictures/fitted.jpg](10mhz-to-1mhz/pictures/fitted.jpg). Specification and
status: [10mhz-to-1mhz-v2/SPEC.md](10mhz-to-1mhz-v2/SPEC.md).

### PicoCPU

![PicoCPU v1.0, 3D view from KiCad](PicoCPU/pictures/board_CAD.png)

The RP2354B board that replaces the 8085 on AB4. Specification and status:
[PicoCPU/SPEC.md](PicoCPU/SPEC.md).

## Licence

The board designs in this folder are open hardware under the CERN Open Hardware Licence
Version 2, Strongly Reciprocal (CERN-OHL-S-2.0). See [LICENSE](LICENSE).

## Note on the MAR-7SM+ footprint

The symbol and footprint library for the MAR-7SM+ is not included, because its licence does not
allow it to be passed on as a library. It comes from SamacSys. The board file still contains the
footprint, so the board opens and can be fabricated as it is. To change the footprint, get the
library for the MAR-7SM+ yourself and add it to the project as a library called `RF`.

## Note on the libraries and 3D models of the PicoCPU

The KiCad library for the SN74LVC16245ADGGR (from TI) and the STEP models for the RP2354B, the
TSSOP-48 translators and the USB-C receptacle are not included, because their licences are
unclear or do not allow them to be passed on. The board file still contains all footprints, so
the board opens and can be fabricated as it is; only the 3D view lacks those parts.

## Note on the SMA jacks of the 10 MHz to 1 MHz converter v2

The STEP model of the Amphenol 901-143 SMA jack (`901-143.STEP`, referred to from the project
folder) is not included, because its licence is unclear. Only the 3D view lacks the two jacks.
