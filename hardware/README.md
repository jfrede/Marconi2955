# Hardware

Add-on boards for the Marconi 2955, as KiCad projects. Each folder has a zip file with the Gerber
and drill files, which can be uploaded to a board maker such as JLCPCB or PCBWay as it is.

| Folder | Board |
|---|---|
| `step-attenuator/` | Solid-state replacement for the coarse step attenuator |
| `om345-replacement/` | Replacement for the OM345 hybrid amplifier, using a MAR-7SM+ |
| `om345-testrig/` | Test fixture for measuring an OM345 or a replacement board |
| `10mhz-to-1mhz/` | Converts a 10 MHz reference signal to 1 MHz |
| `10mhz-to-1mhz-v2/` | Redesign of the converter with SMD parts and a single 5 V supply (v2.0, ordered, not built or tested yet; see its SPEC.md) |
| `PikoCPU/` | PikoCPU: RP2354B board for the 8085 socket, runs the new firmware (v1.0, ordered, not built or tested yet; see its SPEC.md) |

## Pictures

### Step attenuator

![Step attenuator, 3D view from KiCad](step-attenuator/pictures/board_CAD.png)
![Step attenuator, 3D view of the back with the SMA jacks](step-attenuator/pictures/board_CAD_back.png)
![Step attenuator board](step-attenuator/pictures/board_real.jpg)
![Step attenuator fitted in the instrument](step-attenuator/pictures/assembled.jpg)

The photos show a V1.3 board. The design files and the 3D views are V1.5, which has not been built
yet.

Fit the SMA jacks J1 and J2 on the back of the board and all other parts on the front.

Order the board with 4 layers, 1.6 mm thick, and the JLCPCB stackup JLC04161H-3313 (0.0994 mm
prepreg) or an equivalent one. The 50 ohm traces are designed for it. With the common 7628 stackup
they come out at about 65 ohm.

### OM345 replacement

![Original OM345 (left) and the replacement board with a MAR-7SM+ (right)](om345-replacement/pictures/original_vs_replacement.jpg)
![Two replacement boards fitted in the instrument](om345-replacement/pictures/fitted.jpg)
![Frequency response of the original OM345 and the replacement, 0-1 GHz](om345-replacement/pictures/response.png)

### 10 MHz to 1 MHz converter

![10 MHz to 1 MHz converter fitted in the instrument](10mhz-to-1mhz/pictures/fitted.jpg)

The picture shows the first version, with through-hole parts. It uses a 74LS90, a 2N2369 and a
BC308B and needs -12 V besides +5 V. The second version uses a TLV3501 comparator and a 74HC390
and runs from +5 V alone. Specification and status:
[10mhz-to-1mhz-v2/SPEC.md](10mhz-to-1mhz-v2/SPEC.md).

### PikoCPU

![PikoCPU v1.0, 3D view from KiCad](PikoCPU/pictures/board_CAD.png)

The RP2354B board that replaces the 8085 on AB4. Specification and status:
[PikoCPU/SPEC.md](PikoCPU/SPEC.md).

## Licence

The board designs in this folder are open hardware under the CERN Open Hardware Licence
Version 2, Strongly Reciprocal (CERN-OHL-S-2.0). See [LICENSE](LICENSE).

## Note on the MAR-7SM+ footprint

The symbol and footprint library for the MAR-7SM+ is not included, because its licence does not
allow it to be passed on as a library. It comes from SamacSys. The board file still contains the
footprint, so the board opens and can be fabricated as it is. To change the footprint, get the
library for the MAR-7SM+ yourself and add it to the project as a library called `RF`.

## Note on the libraries and 3D models of the PikoCPU

The KiCad library for the SN74LVC16245ADGGR (from TI) and the STEP models for the RP2354B, the
TSSOP-48 translators and the USB-C receptacle are not included, because their licences are
unclear or do not allow them to be passed on. The board file still contains all footprints, so
the board opens and can be fabricated as it is; only the 3D view lacks those parts.

## Note on the SMA jacks of the 10 MHz to 1 MHz converter v2

The STEP model of the Amphenol 901-143 SMA jack (`901-143.STEP`, referred to from the project
folder) is not included, because its licence is unclear. Only the 3D view lacks the two jacks.
