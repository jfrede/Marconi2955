# Marconi 2955 – open firmware

Goal: a functionally equivalent, open re-implementation of the firmware of the Marconi 2955
radio communications test set, with bug fixes and convenience features (quick frequency entry,
user-defined power-on default, plain-text self-test error messages).

## Install it

The firmware runs on the [PicoCPU](hardware/PicoCPU/SPEC.md), a small board in the socket of the 8085. You need no
tools to install it:

1. Open the [update page](https://jfrede.github.io/Marconi2955/) in Chrome or Edge.
2. Save the EEPROM of your instrument there. It holds the calibration data, which cannot be recreated. With a GPIB
   adapter (AR488) this works with the original processor too.
3. Connect the board by USB and install the version you want.

The images are also on the [releases page](https://github.com/jfrede/Marconi2955/releases), with what changed in each
version. To install one by hand, copy the `.uf2` file onto the USB drive that the board shows in its boot loader.

## Layout
- `docs/`   – hardware and behaviour specification (own text, publishable)
- `emu/`    – 8085 emulator and instrument peripherals (C)
- `fw/`     – new firmware (C, platform-neutral with a hardware abstraction layer)
- `tools/`  – helper scripts for building and comparing
- `web/`    – the update page: installs the firmware and backs up the instrument from a browser
- `hardware/` – KiCad projects of the add-on boards
- `docker/` – the browser front panel as a container, to let others try the firmware
- `private/` – original ROMs, manuals, Ghidra project, disassembly. **Not in the repository.**

## Documentation
Start with [docs/architecture.md](docs/architecture.md). The other files in `docs/` explain how
each function works, the registers, the stored data, GPIB, and what is still missing.

## Rules
- Original ROMs, their disassembly and the manual PDFs stay private (see `.gitignore`).
- Only own code and self-written specification are published.
- Before any test on the instrument: back up EEPROM IC13. It holds the calibration data, which
  cannot be recreated. `tools/eeprom_backup.py` does this over GPIB, without opening the instrument,
  see [docs/gpib.md](docs/gpib.md#writing-to-memory). The NOVRAMs hold only the current settings;
  GPIB `SV` reads them out if you want to keep them.

## Licence

- `fw/`, `emu/`, `tools/` and `web/`: GNU General Public License, version 3 or later (GPL-3.0-or-later). See [LICENSE](LICENSE).
- `docs/`: Creative Commons Attribution 4.0 International (CC BY 4.0). See [docs/LICENSE](docs/LICENSE).
- `hardware/`: CERN Open Hardware Licence Version 2, Strongly Reciprocal (CERN-OHL-S-2.0). See [hardware/LICENSE](hardware/LICENSE).

Original ROMs and manuals are not part of this project and are not covered by these licences.
