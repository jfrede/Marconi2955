# Step attenuator, version 2

Solid-state replacement for the coarse step attenuator AT1 of the Marconi 2955: 100 dB in three
switched groups of 20, 40 and 40 dB. Version 2 puts each 20 dB stage into a shielded chamber of its own.

Status: built, tested and fitted in the instrument, see [Measurements](#measurements). The figures marked
"calculated" have not been measured.

![V2.0 fitted in the instrument, seen from the back with the two SMA jacks](pictures/fitted.jpg)
![Component side of the board, with the milled lid behind it](pictures/board_and_lid.jpg)

| File | |
|---|---|
| `Marconi_2955_Step_Attenuator.kicad_pro` | KiCad 10 project |
| `Marconi_2955_Step_Attenuator-v2.0.zip` | Gerber and drill files for the order |
| `case/lid-14mm.step` | lid with the threads for the chassis, replaces the aluminum profile |
| `case/lid-7mm.step` | the same chambers, only as a cover |
| `case/lid.py` | makes both lids |

## Why a new version

A V1.3 board at 100 dB, measured on the bench with a spectrum analyzer and its tracking generator. The
sum of the five stages is about 99 dB:

| MHz | 145 | 200 | 300 | 361 | 435 | 600 | 671 | 800 | 1000 | 1180 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| dB | 98 | 98 | 91 | 80 | 88 | 78 | 66 | 78 | 80 | 67 |

Up to 200 MHz the board is fine. Above that a signal bypasses the stages, with resonances at 361, 671 and
1180 MHz.

| Change | Effect |
|---|---|
| Board taken out of its aluminum profile | none |
| 1 nF from each control line to ground, at all five stages | none |
| 1 nF from the +5 V plane to ground, at both ends of the board | resonances move up to 375, 690 and 1202 MHz |

The cause is most likely the +5 V plane. With the ground plane 0.1 mm next to it, it forms a resonator as
long as the board, and the decoupling capacitors act as inductors above about 200 MHz. A calculation
with 1.1 nH for each of the five capacitors and a dielectric constant of 4.5, fitted to the first two
resonances, gives 1187 MHz for the third. The signal probably gets in and out where the pins of the SMA
jacks pass through the plane.

V1.5 has the same pair of planes inside the board, so it is likely to behave in the same way. V2.0 has none
of these resonances.

## Requirements

| | |
|---|---|
| Attenuation | 0, 20, 40, 60, 80 and 100 dB |
| 100 dB | within 0.5 dB of the sum of the three groups measured alone |
| Isolation, board without U1 to U5 | at least 125 dB |
| Frequency | 0.4 to 1000 MHz |
| RF input | at most +29.3 dBm, absolute maximum of the HMC802A |
| Supply | +5 V from the instrument |
| Control | three open-collector outputs of the instrument, low = attenuation on |

## Mechanics

The board only fits into the instrument with the 14 mm lid, because it has no holes for the aluminum profile
any more. It needs the lid for its isolation, too, see [Measurements](#measurements).

The lid is milled from one piece of aluminum and sits on the component side. The closed ground on the back of
the board is the other half of the chambers, so there is no plate.

All positions in mm, seen from above on the component side with J1 OUT on the left. x runs from the left edge
of the board, y from the upper edge (FB1 to FB5), z up from the board.

| | x | y |
|---|---|---|
| Board | 0 to 125 | 0 to 20 |
| J1 OUT, back side | 9.00 | 10 |
| J3 IN, back side | 102.72 | 10 |
| U1 to U5, centers | 22.74, 38.86, 54.99, 71.12, 87.25 | 9.75 |
| J2 pin 1, component side | 115.68 | 14.95 |
| Lid, 14 mm high | 0 to 110 | 0 to 20 |
| Walls between the chambers, 3 mm, centers | 30.80, 46.93, 63.06, 79.19 | |
| End wall towards J2, 3 mm | 107 to 110 | |
| Walls along the edge, 1 mm | | 0 to 1 and 19 to 20 |
| M2 holes through the board, 2.2 mm | 2.70 | 2.7 and 17.3 |
| | 30.80, 46.93, 63.06, 79.19 | 4 and 16 |
| | 108.50 | 6 and 16 |
| M3 threads for the chassis, z = 10 | 9 and 99 | from the side y = 0, 8 mm deep |

- The chambers are 5 mm deep, with inside corners of 1.5 mm radius.
- The 50 ohm line passes the four inner walls in slots 2 mm wide and 1.5 mm high.
- The lid is screwed on from the back of the board with M2 × 6. The STEP files have core holes only, 1.6 mm for
  M2 and 2.5 mm for M3. The threads are cut afterwards.
- The frame of the instrument has a hole every 10 mm, so the lid hangs on two of them 90 mm apart. Deviations
  of 1 to 2 mm do not matter, because the cables give way that much.
- No anodizing. Bare or chromated aluminum.
- J2 stays outside the lid, on the component side, opposite the SMA jacks.

## Layers

4 layers, 1.6 mm, stackup JLC04161H-7628, the default of JLCPCB: 0.2104 mm from F.Cu to In1.Cu, dielectric
constant 4.4. V1.5 has JLC04161H-3313 with 0.0994 mm.

The 50 ohm line is 0.31 mm wide with 0.2 mm gap to the ground beside it, which gives 48 ohm (calculated with a
field solver). The 0.35 mm of the JLCPCB calculator are for ground 0.508 mm away or none beside the line.

| Layer | Use |
|---|---|
| F.Cu | parts, RF, ground |
| In1.Cu | ground only |
| In2.Cu | control lines and +5 V as traces, ground everywhere else |
| B.Cu | ground only, apart from the pads of J1, J3 and J2 |

- **Under the lid:** ground on F.Cu without solder mask, 0.1 mm wider than the contact face of the lid, and two
  rows of ground vias in every wall.
- **RF under a wall:** straight on, on F.Cu, through a slot in the wall 2 mm wide and 1.5 mm high.
  Only the trace runs through the slot, no parts. Solder mask stays on the trace.
- **+5 V is no longer a plane, and never on the back.** It runs as a 0.5 mm trace on In2.Cu along the lower edge
  of the board, with a branch to the ferrite bead of each stage. The control lines run along the upper edge. The
  branches cross below the 50 ohm line, with the ground on In1.Cu in between.

## Filters

Each stage has a filter of its own in the control line and in +5 V, right where the via comes up. The
HMC802A draws so little current (30 µA at V1, 0.33 mA at Vdd) that a resistor does in the control line and
the ferrite bead does not saturate. The 22 ohm damp the resonance of the bead with the 100 nF at about
340 kHz.

| Line | Filter | 10 MHz | 100 MHz | 300 MHz | 1 GHz |
|---|---|---:|---:|---:|---:|
| V1 | 1 k, 1 nF | 36 dB | 61 dB | 58 dB | 44 dB |
| Vdd | ferrite bead 1 k and 22 ohm, 100 nF | 65 dB | 64 dB | 53 dB | 35 dB |

Calculated with 1 nH per capacitor, 0.05 pF across the resistor, a typical bead with 1 k at 100 MHz and
0.5 pF, and a 50 ohm source. From one stage to another a signal passes two of them. Place the capacitor with
its own ground via at the pad. Keep the two sides of a filter apart, otherwise they couple past the resistor.

The pull-up of 22 k sits at the HMC802A, between V1 and the filtered Vdd. With the output of the instrument
on, it forms a divider with the 1 k. V1 is then at about 0.3 V, and the HMC802A needs 0.8 V or less. With the
output off, V1 is at about 4.3 V, and it needs 2 V or more. A pull-up of 4.7 k would be too small here,
because V1 would stay at about 1 V. The rising edge settles within 0.2 ms. (All calculated.)

## Connections

### J2, ribbon cable from the instrument

| Pin | Net |
|---|---|
| 5, 7, 9 | +5V |
| 4 | 20 dB, stage 1 |
| 8 | 40 dB, stages 2 and 3 |
| 1 | 40 dB, stages 4 and 5 |
| 2, 3, 6, 10 | not connected |

The numbers follow the Marconi manual. On V1.5 they were turned by 180°: pin n there is pin 11 − n here.
The contacts are in the same place, so the ribbon cable fits both boards.

There is no ground on J2, because the original attenuator only had relays between +5 V and the outputs.
The current of the pull-ups returns through these outputs. Only about 2 mA for the five HMC802A flow
through the ground of the board. It gets this ground through the lid, which is screwed to the chassis, and
through the SMA cables.

C28, 10 µF in 1210, sits next to J2 between +5V and GND.

V1.5 has one pull-up per stage, too, but on the line side. With 22 k each output sinks less than 1 mA.

### RF path

J1 – C2 – U1 – C8 – U2 – C14 – U3 – C20 – U4 – C26 – U5 – C32 – J3. Pin 3 (RF1) of each HMC802A points
to J1, pin 10 (RF2) to J3. The six capacitors are 100 nF and cost about 0.24 dB at 0.4 MHz (calculated).

C8, C14, C20 and C26 sit between pin 10 and the place of the next wall, center about 2.5 mm behind the pin.
The middle between two stages stays free for the wall.

### Each stage

| Pin of the HMC802A | U1 | U2 | U3 | U4 | U5 |
|---|---|---|---|---|---|
| Control line, pin of J2 | 4 | 8 | 8 | 1 | 1 |
| 14, V1: 1 k in series | R1 | R4 | R7 | R10 | R13 |
| 14, V1: 22 k to Vdd | R2 | R5 | R8 | R11 | R14 |
| 14, V1: 1 nF at the pin | C1 | C7 | C13 | C19 | C25 |
| 1, Vdd: ferrite bead 1 k in series | FB1 | FB2 | FB3 | FB4 | FB5 |
| 1, Vdd: 22 ohm in series with it | R3 | R6 | R9 | R12 | R15 |
| 1, Vdd: 100 nF at the pin | C3 | C9 | C15 | C21 | C27 |
| 5, ACG1: 100 nF | C4 | C10 | C16 | C22 | C29 |
| 7, ACG2: 100 nF | C5 | C11 | C17 | C23 | C30 |
| 8, ACG3: 100 nF | C6 | C12 | C18 | C24 | C31 |
| 2, 4, 6, 9, 11, 12, 13, 15, 16, 17 | GND | GND | GND | GND | GND |

All parts are 0603 unless stated otherwise. 1 nF are C0G, 100 nF are X7R. J1 and J3 are Würth
60312002114503 as on V1.5.

On the back: `Marconi 2955 Step Attenuator`, `V2.0` and `github.com/jfrede/Marconi2955`, 1.0 mm high,
0.15 mm lines.

## Assembly

- **Sides:** J1 and J3 go on the back, all other parts on the front.
- **HMC802A:** it has no leads, so its joints are hard to see. Tin the ground pad thinly, otherwise the chip
  floats up and pins at the edge stay open. The vias in this pad are open on purpose: press the chip down
  while the solder is liquid, and the surplus leaves through them to the back. Hot air is enough.
- **Check the pins ACG1 to ACG3 before the lid goes on.** Measure their capacitors on the board with an LCR
  meter at 100 kHz, without power, and compare the five stages. A loose 100 nF capacitor read about 90 nF, and
  one on a soldered pin about 100 nF, because the chip lies in parallel. A capacitor that reads like a loose
  one has no contact to the chip.
- **Test at a few MHz, too.** An open ACG pin only shows at low frequencies: with two of them open, a stage had
  11 dB instead of 20 dB below 10 MHz, but its normal attenuation above 300 MHz.
- **Lid:** all twelve M2 screws, then the two M3 screws to the chassis.
- **Level:** calibrate it after fitting the board, see `tools/calibrate_level.py` in
  [docs/gpib.md](../../docs/gpib.md). The instrument corrects each 10 dB step by up to 2.0 dB (`F700` to `F70B`).

## Tests

On the bench, +5 V at J2 pin 5 and ground at the SMA jacks. A control line is at 20 or 40 dB when it is
connected to ground, and at 0 dB when it is open. At 1, 7, 145, 300 and 435 MHz, and up to 1300 MHz if
possible:

| Test | Passed when | Result |
|---|---|---|
| Board with only J1 and J3 fitted, lid closed | at least 125 dB below the input | passed up to 703 MHz, 114 to 122 dB from 753 to 1003 MHz |
| If that fails: both cables off the board and terminated | shows the share of the test set-up | 125 dB or more up to 1003 MHz |
| 20, 40 and 40 dB alone, then 60, 80 and 100 dB | 100 dB within 0.5 dB of the sum | passed up to 1003 MHz |
| Loss and match up to 1 GHz, all stages at 0 dB | recorded | loss 2.5 to 5.6 dB, match not measured |
| In the instrument, 10 dB steps at 300 MHz | no growing error towards low levels | not measured yet |

## Measurements

One board, measured with a spectrum analyzer and its tracking generator at 0 dBm.

### Attenuation

In the instrument, which selected the steps, with the lid closed. In dB, against the 0 dB position:

| MHz | 20 dB | 40 dB, stages 4 and 5 | 60 dB | 80 dB | 100 dB | 100 dB against 20 + 80 dB |
|---|---:|---:|---:|---:|---:|---:|
| 0.4 | 19.3 | 39.5 | 59.1 | 78.7 | 98.2 | −0.24 |
| 1 | 19.4 | 39.7 | 59.2 | 79.0 | 98.5 | −0.04 |
| 7 | 19.4 | 39.7 | 59.3 | 79.0 | 98.5 | −0.07 |
| 23 | 19.4 | 39.8 | 59.3 | 78.9 | 98.4 | −0.04 |
| 53 | 19.5 | 40.1 | 59.4 | 79.2 | 98.6 | 0.08 |
| 103 | 19.4 | 40.0 | 59.4 | 79.3 | 98.8 | −0.06 |
| 145 | 19.4 | 39.7 | 59.1 | 78.8 | 98.2 | −0.06 |
| 203 | 19.4 | 39.7 | 59.0 | 78.9 | 98.2 | 0.08 |
| 303 | 19.4 | 39.6 | 58.9 | 78.7 | 98.1 | −0.09 |
| 435 | 19.4 | 39.9 | 59.2 | 78.8 | 98.2 | 0.01 |
| 603 | 19.4 | 40.1 | 59.5 | 79.4 | 98.7 | 0.10 |
| 671 | 19.6 | 40.0 | 59.5 | 79.2 | 98.3 | 0.47 |
| 803 | 19.4 | 40.0 | 59.6 | 79.2 | 98.8 | −0.18 |
| 1003 | 20.0 | 40.5 | 60.2 | 80.2 | 99.7 | 0.46 |

"Against 20 + 80 dB" shows how much is missing at 100 dB, compared with these two steps added. More than 0.5 dB
would mean that a signal bypasses the stages.

![Attenuation at 100 dB from 50 to 1400 MHz, V2.0 and V1.3](pictures/attenuation_100dB.png)
![Attenuation at 80 dB from 50 to 1400 MHz, V2.0 and V1.3](pictures/attenuation_80dB.png)

### Loss at 0 dB

![Loss at 0 dB from 50 to 1000 MHz, V2.0 and V1.3](pictures/loss_0dB.png)

### Isolation of the board without U1 to U5

In dB below the input:

| MHz | 145 | 303 | 435 | 671 | 703 | 753 | 803 | 853 | 953 | 1003 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Without the lid | 123 | 110 | 110 | 100 | 97 | 97 | 101 | 105 | 105 | 100 |
| With the lid, all twelve screws | 138 | 132 | 130 | 127 | 132 | 122 | 120 | 120 | 114 | 118 |

Above 750 MHz most of the rest probably runs along the outside of the cables and connectors: a hand on the IN
connector lowered the level at 953 MHz by 7 to 9 dB. For a later version it may help to connect the ground pins of
J1 and J3 without thermal reliefs and to open the solder mask around the jacks (not tested).
