# LAN module: Ethernet in place of the GPIB board

**Status: future idea.** Nothing is drawn, built or ordered, and there is no firmware for it. This
document collects what is known about the connector and the registers and proposes a design, so that
the work can start from here. What is calculated or still has to be measured is marked as such.

The 2955 can have a GPIB board (unit AG0, board AG1) at the rear panel. The LAN module takes its
place on the same connector. The instrument sees the GPIB chip it knows; on the network, programs
reach the instrument through VISA or a plain TCP socket and use the commands in
[docs/gpib.md](../../docs/gpib.md).

The instrument itself is not changed. The module is meant to work with the new firmware and with
the original ROMs, on the 8085 and on the [PicoCPU](../PicoCPU/SPEC.md). To go back, plug the GPIB
board in again.

The PicoCPU already takes the same commands on its USB port. The module is for instruments that
still have the 8085, and for those that should be on the network.

## What the module has to do

- Answer at `E040`-`E04F` like the GPIB board with a uPD7210.
- Be ready before the instrument looks for the GPIB chip, which it does only once after power-on.
- Drive the data bus only while it is being read. AB1, AB3, AB5 and AB6 share this bus.
- Pass commands and answers over Ethernet, with serial poll, service request and device clear.
- Keep commands from the network away from the calibration data, unless a switch on the module
  allows them.
- Add no interference that the receiver or the generator can pick up.

Not planned: GPIB and LAN at the same time, Wi-Fi, Power over Ethernet, and the talk-only mode for
a printer.

## Connection to the instrument

### Connector PLC on AB1

From the circuit diagrams of AB1 and of the GPIB unit (service manual, chapter 7, Figs. 10 and 30).
Their contact numbers agree. The AB1 diagram calls contact 18 RST 6.5, but the GPIB diagram and the
original firmware have it on RST 5.5. Directions are seen from the module.

| Contact | Signal | Direction | On the module |
|---|---|---|---|
| 1 | 0 V | | GND |
| 2 | D0 | both | U2 |
| 3 | RESET, active high | in | U2 |
| 4-10 | D1-D7 | both | U2 |
| 11-14 | A0-A3 | in | U2 |
| 15 | /RD | in | U2 |
| 16 | /WR | in | U2 |
| 17 | /CS | in | U2 |
| 18 | RST 5.5, interrupt, active high | out | GPIO 22 through 100 R |
| 19 | 5 MHz clock | in | not used, test pad |
| 20 | +5 V | | supply |

AB4 holds contact 18 low with 15 k when no board is fitted, so the module may leave it open until
its firmware runs.

### How AB4 makes the strobes

From AB4 sheet 3 (Fig. 18):

- IC8 selects a board only while the processor's /RD or /WR is low. So /CS on contact 17 is high
  outside a bus cycle.
- /RD and /WR on contacts 15 and 16 are gated with /CS in IC34. They only go low when the
  processor accesses `E040`-`E04F`. /CS falls first.
- D0-D7 come from the bus buffer IC7 (74LS245), which AB4 calls the quiet data bus. A0-A3 come from
  the latch IC6 and are valid before the strobe.
- EPROMs, RAM, EEPROM and NOVRAMs sit on the processor's side of IC7. A fault of the module on the
  bus cannot write to them, but it can stop the instrument from working. If the instrument does not
  start, unplug the module first.
- Commands from the network can write to the memory; see "Protecting the memory".

### Timing

| | The module | uPD7210 (data sheet) |
|---|---|---|
| Data valid after /RD falls | within 200 ns | 150 ns |
| Bus released after /RD rises | within 80 ns | 80 ns |
| Data and address taken after /WR rises | within 100 ns | at the edge |
| Ready for the next access, with all registers up to date | within 1.5 us | 250 ns |

- An 8085 at 400 ns per T state still reads correctly about 300 ns after /RD falls on contact 15
  (calculated with the longest gate delays). The PicoCPU samples about 700 ns after its own /RD.
- /RD is low for about 0.5 us with the 8085 and 0.8 us with the PicoCPU.
- Between two accesses to the module there are at least 1.9 us with the PicoCPU, and about 2.2 us with
  the 8085 (calculated for the shortest case in the original firmware).
- IC7 turns round as soon as the processor's /RD rises, while the module still drives the bus for
  a moment. The GPIB board does the same. The series resistors on D0-D7 limit the current.
- The processor leaves reset roughly 1 to 2 s after power-on (calculated from 100 k and 33 uF). The
  original firmware then addresses the chip after another 0.23 s (emulator).

## Registers

Only what the two firmwares use. All other bits read 0.

| Address | Read | Write |
|---|---|---|
| `E040`-`E047` | On the GPIB board the address switches, inverted: bits 4-0 address, bit 5 talk only. The module has none and returns `F9`: address 6, not talk only. | |
| `E048` | Data in | Data out |
| `E049` | Status 1: bit 0 data in, 1 data out, 2 error, 3 device clear, 4 end. Reading clears it. | Interrupt mask 1 |
| `E04A` | Status 2: bit 0 address change, 1 remote change, 2 lockout change, 4 remote, 5 lockout. Reading clears bits 2-0. | Interrupt mask 2 |
| `E04B` | The status byte. Bit 6: the service request has not been polled yet. | Status byte, bit 6 requests service |
| `E04C` | Bit 1 addressed to talk, bit 2 addressed to listen, bit 6 always 1, bit 7 always 0 | Address mode: `01` normal, `80` talk only |
| `E04D` | | Auxiliary command, see below |
| `E04E` | The address last written with bit 7 clear; bit 7 reads 0 | Address. `E0` switches the second address off. |
| `E04F` | | End-of-string byte: `0A`, or `03` after the `EX` command |

| Auxiliary command | Effect |
|---|---|
| `02` | Chip reset, as with the RESET line: status, masks and status byte cleared, off the bus |
| `00` | On the bus again |
| `05` | Return to local, unless locked out |
| `23` | Clock setting, ignored |
| `8C` | The end-of-string byte ends a reception and an answer (compared in 7 bits) |
| `A0` | Interrupt output active high |

Rules that matter:

- **Bit 7 of `E04C` must read 0**, also after `80` was written. The original firmware writes `80`
  at start and reads the bit back: an Intel 8291A returns 1, a uPD7210 returns 0. For the 8291A it
  uses another command to return to local. A uPD7210 returns 1 only when it has become the
  controller of the bus, which must not happen here.
- **Presence test.** Both firmwares write `00` and `1F` to `E04E` and expect to read them back.
  Otherwise the instrument runs without GPIB until the next start.
- **Interrupt.** Contact 18 is high while a status bit is set whose mask bit is set. The original
  firmware uses the masks `3F` and `07`. The new firmware writes 0 and polls instead.
- **No lost events.** Every change of the addressing, of remote and of lockout sets its bit in
  `E04A`. Reading a status register clears only the bits that the instrument has really got. A bit
  that arrives during the read stays for the next one.
- **Data in.** The next byte follows after the instrument has read the last one.
- **Data out.** Bit 1 of `E049` is set when the instrument is addressed to talk and the chip can
  take a byte, again after every byte, and also after the last one of an answer.
- **Bytes that nobody takes.** With several answers waiting, the instrument may write the first byte
  of the next one before the module has ended the addressing. The chip drops a byte that comes after
  the end of an answer or without the addressing, and sets the error bit. Both firmwares then send
  the byte again, so the module must do the same.

The service manuals of the 2955 and 2955R list an Intel 8291A as IC3, but there are boards with a
NEC uPD7210. The module plays the uPD7210, whichever chip was fitted. This was checked in the
emulator with software version 16 of the original firmware. Other versions, and the ROMs of the
2955A and 2955R, have not been looked at.

What the network does, and what the instrument sees of it:

| On the network | At the registers |
|---|---|
| A line arrives | Remote, addressed to listen, then one data in per byte, "end" with the last |
| A program reads | Addressed to talk, then data out until the end-of-string byte |
| Serial poll | Nothing. The module answers from `E04B` and clears bit 6. |
| Device clear | Device clear |
| Go to local, lockout | Remote and lockout change |
| The connection ends | Local, no lockout |
| The instrument requests service | Bit 6 written to `E04B` becomes a service request on the network |

## Network side

| Service | Port | |
|---|---|---|
| VXI-11 | 111 (port mapper) and further TCP ports | VISA name `TCPIP::<host>::inst0::INSTR`. Write, read, serial poll, device clear, remote and local, lock, service request |
| Raw socket | TCP 5025 | VISA name `TCPIP::<host>::5025::SOCKET`. One line per command, answers come by themselves |
| Web page | TCP 80 | State, network settings, update of the module's firmware |
| mDNS | UDP 5353 | Name `m2955-<last digits of the MAC address>.local`, announces the services |

- **One controller at a time.** While one program is connected, others are refused. VXI-11 clients
  can share the instrument through the protocol's lock.
- **VXI-11 reads only when the program reads.** Reading an answer clears the status byte, so the
  module must not fetch it in advance. "Data ready" and service requests then work as on GPIB.
- **On port 5025 the module fetches every answer at once** and sends it on. There is no serial poll
  on this port.
- **`*IDN?` is answered by the module**, with the answer to `VN` as the version. The 2955 is older
  than IEEE 488.2; both firmwares take `*IDN?` as a syntax error (emulator). Everything else is
  passed on unchanged.
- **Timeouts.** The instrument may take no commands for a while, for example as long as a program has
  the USB port of the PicoCPU open. The module then reports a timeout and stays ready.
- **Address:** DHCP, then a link-local address, or a fixed address set on the web page. Holding the
  LAN RESET button for 5 s goes back to DHCP and clears the password.
- **MAC address:** the W5500 has none of its own. Use a locally administered one, made from the
  chip ID of the RP2354A.
- **Sockets:** the eight sockets in the W5500 are too few for these services at once. Run lwIP on
  the RP2354A and use the W5500 as a plain Ethernet interface (MACRAW mode).

**It is not an LXI device.** It offers what most programs use of one, but the LXI Device Specification
(1.6) also asks for HTTPS, an IVI driver and the LXI identification interface, among other things.
The name and the logo are trademarks of the LXI Consortium, so keep them off the board and the web page.

### Protecting the memory

Once `SE` has allowed it, `PO` and `DU` write to the memory, and `FW` and `FE` change the new
firmware's frequency response table. The original firmware lets `PO` and `DU` overwrite the
calibration data, and VXI-11 and the raw socket have no login.

- By default the module refuses a line that contains one of these five commands and passes on nothing
  of it. VXI-11 reports an error. On port 5025 nothing comes back, but the web page shows the refused
  line.
- A slide switch on the module allows them. The same switch allows an update of the module's firmware
  over the network; over USB it always works.
- The output of `SV` contains `SE` and `DU` commands, so sending saved settings back needs the switch.
- The check has to split a line into commands as the firmware does, because the text of `WR` may
  contain any letters. In doubt it refuses the line.
- Changing settings on the web page takes a password, which is set on the first visit.

## Proposed hardware

```
AB1 PLC ══ ribbon ══ J1 ── U2 74LVC16245A ── U1 RP2354A ── SPI ── U3 W5500 ── J2 RJ45
                      └── +5 V ── U4 3.3 V ──────┴───────────────────┘
```

| Ref | Part | Package | Notes |
|---|---|---|---|
| U1 | RP2354A | QFN-60, 0.4 mm pitch | 30 GPIO, 2 MB flash inside. Circuit as on the PicoCPU |
| U2 | 74LVC16245A | TSSOP-48 | 3.3 V, all pins accept 5 V. The type the PicoCPU uses on the same kind of bus; do not use the bus-hold variant |
| U3 | W5500 | LQFP-48 | Ethernet MAC and PHY, circuit from WIZnet's reference schematic |
| U4 | 3.3 V low-dropout regulator, at least 500 mA | SOT-223 | turns up to about 0.3 W into heat, so not the SOT-23-5 type of the PicoCPU |
| Y1, Y2 | 12 MHz for U1, 25 MHz for U3 | 3225 | |
| J1 | box header, 2 x 10, 2.54 mm, keyed | THT | pin number = contact number of PLC |
| J2 | RJ45 with transformer and two LEDs | THT | |
| J3 | USB-C, USB 2.0 | SMD | flashing; diode-OR with +5 V as on the PicoCPU |
| D1 | LED, red and green | | LAN status |
| SW1 | LAN RESET button, recessed | | |
| SW2 | slide switch "memory writes" | | inside the instrument, seldom needed |
| R | 33 R in series with D0-D7, between U2 and J1 | 0603 | |
| R, C | all others | 0603 minimum | |

### Bus translator

| Half of U2 | Module side | Instrument side | Direction |
|---|---|---|---|
| 1 | GPIO 0-7 | D0-D7 | GPIO 26, high = towards the instrument. 10 k pull-down |
| 2 | GPIO 8-15 | A0-A3, /CS, /RD, /WR, RESET | always towards the RP2354A |

Both /OE pins go to GND. With the pull-down on GPIO 26, U2 cannot drive the data bus until the
firmware runs. For a read, first turn U2 round and then switch GPIO 0-7 to output; afterwards the
other way round, so that the two never drive against each other.

### GPIO

| GPIO | Use |
|---|---|
| 0-7 | D0-D7 |
| 8-11 | A0-A3 |
| 12, 13, 14, 15 | /CS, /RD, /WR, RESET |
| 16-21 | W5500: MISO, /CS, SCK, MOSI, /RST, /INT |
| 22 | RST 5.5 |
| 23, 25 | LAN status LED, red and green |
| 24 | +5 V of the instrument present (divider from contact 20) |
| 26 | Direction of the data half of U2 |
| 27 | LAN RESET button to GND, pull-up |
| 28 | Memory write switch to GND, pull-up: open = blocked |
| 29 | Test pad |

This is chosen to match WIZnet's W5500-EVB-Pico2 board, which has the W5500 on GPIO 16-21 and brings out
GPIO 0-15, 22 and 26-28. It can serve as the prototype with the same firmware.

GPIO 24 is needed because of the USB socket. With the instrument off and USB plugged in, /CS and
/RD read low, which looks like a read. The module serves the bus only while +5 V is there and RESET
is low.

### Serving the bus

- **Reads:** a PIO state machine waits for /RD, takes A0-A3 and gets the byte from a table of 16
  bytes in RAM through two chained DMA channels. This takes about 25 clock cycles, 170 ns at 150 MHz
  (estimated). It then reports the address and the byte it sent, so that core 1 knows which status
  bits to clear.
- **Writes:** a second state machine takes address and data when /WR rises.
- **Core 1 does nothing else.** It updates the table and the status bits, runs from RAM, and does not
  wait for the network or for the flash, which cannot be read while it is written.
- **The bus service must not stop while the instrument is on.** With no module answering, the new
  firmware reads whatever is left on the bus and may take it for a device clear. After an
  update of the module's firmware, switch the instrument off and on.
- The register model is plain C without access to the hardware, so that the emulator can run it in
  place of its own model of the chip.

### Supply

| | Current |
|---|---|
| W5500, 100 Mbit/s | 132 mA (data sheet, typical) |
| W5500, 10 Mbit/s | 79 mA (data sheet, typical) |
| RP2354A | 11 to 15 mA (data sheet, example programs at 150 MHz); plan for 50 mA |
| For comparison: uPD7210 alone | up to 180 mA (data sheet), plus four bus transceivers |

So the module should take no more from the +5 V than the GPIB board. USB must never feed the
instrument's +5 V.

### Interference

The module sits next to a sensitive receiver and a generator that goes down to -140 dBm. It brings a
25 MHz crystal, and the 12 MHz of the RP2354A has harmonics at 144.000 and 432.000 MHz, inside
amateur bands. The PicoCPU has a 12 MHz crystal too.

- Run the link at 10 Mbit/s, half duplex. That is plenty for these commands, takes less current and
  avoids the 125 MHz of the faster mode. If no link comes up, for example at a port that no longer
  does 10 Mbit/s, the firmware switches to auto-negotiation.
- Use a linear regulator. The only switching regulator is the one inside the RP2354A.
- Four layers with a solid ground plane, but no copper under the transformer of J2.
- Connect the shield of J2 to the rear panel through 1 nF, 2 kV, with 1 M in parallel, so that a
  shielded cable makes no ground loop.
- The data lines of the quiet bus must not move outside a read.

## Mechanics

- AG1 measures about 104 x 66 mm, scaled from its layout drawing (Fig. 30a), which the manual prints
  at full size. The GPIB connector and the address switches are at one of the short edges, at the
  rear panel. The connector's two screw holes are about 47 mm apart.
- J2, D1, SW1 and J3 go to the same edge, behind a small plate that covers the GPIB opening. With J3
  there, the USB port can be reached with the instrument closed, unlike that of the PicoCPU.
- PLC on AB1 is a double-row header with 0.64 mm square pins, probably on a 2.54 mm grid. The ribbon
  cable of AG1 appears to be soldered to it, so the module needs its own cable.
- A plug put on the wrong way round swaps 0 V and +5 V. Key the cable and mark contact 1 on both ends.
- On the back: name, version and `github.com/jfrede/Marconi2955`, as on the other boards.

## Order of work

1. **Interference.** Put a W5500-EVB-Pico2 with a network cable and its own supply in the place of
   the GPIB board, without connecting it to the bus. Compare the noise of the receiver test and the
   spurious signals of the generator with the board on and off, at 10 and 100 Mbit/s. If this fails,
   the idea ends here, or becomes an external adapter from LAN to GPIB.
2. **Register model** in the emulator, against the original ROM and the new firmware.
3. **Prototype on the bench.** A second Pico plays the bus cycles; a logic analyzer checks the times
   above. GPIO 0-22 accept 5 V while the board is powered, so the prototype needs no U2. Its other
   pins do not.
4. **Prototype in the instrument,** powered from contact 20 only, without USB. Back up the EEPROM
   with `tools/eeprom_backup.py` while the GPIB board is still fitted.
5. **Schematic and layout.**

## Still to be measured

- Contacts 1 to 20 of PLC against the pins of the chip on AG1, with a meter and the instrument off.
- Outline, fixing and height of AG1, the opening in the rear panel, the space behind it, the length
  of the cable.
- Width of /RD and /WR on PLC, with the 8085 and with the PicoCPU.
- Current that AG1 takes from the +5 V.

## Later, perhaps

- **HiSLIP** (TCP 4880), the successor of VXI-11.
- **AR488 commands** on TCP 1234, the port of the Prologix GPIB-ETHERNET, and on the USB port, with
  the parser from `fw/ar488.c`.
- **More than GPIB, with the new firmware only.** `E041`-`E047` just repeat the address switches on AG1.
  The module could use them to give the firmware its IP address for the HELP page, or to show the
  instrument's screen and keys in a browser.
