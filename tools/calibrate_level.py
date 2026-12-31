#!/usr/bin/env python3
"""Measures and calibrates the RF generator level of a Marconi 2955, with a spectrum analyser.

The instrument is set over GPIB (AR488 adapter), the level is read from a SCPI spectrum analyser
over LXI (tested with a Siglent SVA1015X). The procedure follows the service manual, Chap. 5-2,
"RF output level calibration":

    r32      live level at the N socket, 300 MHz, -20.5 dBm, while R32 on AB6 is adjusted
    measure  the eleven 1 dB positions (N socket, -20.5 to -30.5 dBm, stepped down with LEVEL DOWN
             so that no pad switches) and, with --steps, the twelve 10 dB steps (BNC socket)
    trim     like measure, then proposes new 1 dB trims (F70C-F716) and writes them after YES
    steps    like measure --steps, then proposes new step offsets (F700-F70B) and writes them
    pad      compares the N socket with the BNC socket, then proposes the real loss of the N socket's
             pad (F694) and writes it. Needs the new firmware, the original does not use it

Only trim, steps and pad write, and only after the whole EEPROM was saved to a new file and the
proposal was confirmed with YES. tools/eeprom_backup.py restore puts a saved image back.

With the new firmware (not the original) the level can also follow a frequency response table,
kept in the flash of the RP2350 board, not in the EEPROM (docs/gpib.md, commands FQ to FO):

    measure-response  the level at the N socket from 0.4 MHz up, against 300 MHz, as it is now
    response          switches the table off, measures, proposes a new table and writes it after
                      YES and a backup of the old one, then measures again with the new table
    save-response     only saves the table in the instrument to a file

The table holds, for each frequency, the correction in 0.01 dB that brings the level to the one
at 300 MHz, where R32 and the EEPROM calibrate it. Between two points the firmware interpolates,
below the first and above the last point it does not correct. --max-mhz ends the table early,
for example at 100 MHz; above that the level stays as without a table. The table belongs to this
one instrument: it carries a fingerprint of the EEPROM's calibration data from F717 on. Keep the
backups to yourself, they hold measurements of your instrument. The analyser's and the cable's
own frequency response go into the table; --cable takes a CSV file "MHz,loss dB" for the cable.

How the firmware uses the data (see fw/level.c): the attenuation in 0.1 dB is split into a 10 dB
step s and a position p = 0-110 within it. The fine level DAC takes table[p + F700[s]] and adds
F70C[p // 10] (signed) in counts of the 10 bit DAC. One table entry is about 0.1 dB, so raising a
step offset by one lowers that step by about 0.1 dB. One trim count is about 0.01 dB at the top of
the range and about 0.03 dB at the bottom; the trim command learns the real value as it goes.

The analyser is only as accurate as its absolute level: a Siglent SVA1015X is specified to
+-1.2 dB, the manual asks for a power sensor of +-0.15 dB. The 1 dB positions and the 10 dB steps
are relative measurements and much better than that. The step measurement changes the analyser's
attenuator and preamplifier on the way down and links the settings through steps measured in both.

Linux only, no further packages. Needs eeprom_backup.py next to it.
"""
import argparse
import math
import os
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from eeprom_backup import Failure, Instrument, read_twice, save_image, write_checked  # noqa: E402

STEP_OFFSET = 0xF700  # 12 bytes, one per 10 dB step
DB_TRIM = 0xF70C      # 11 signed bytes, one per 1 dB position
N_PAD = 0xF694        # one byte, 0.1 dB, new firmware only; outside N_PAD_RANGE it counts as 20 dB
N_PAD_RANGE = (170, 230)
N_PAD_NOMINAL = 200
STEPS = 12
TRIMS = 11
STORE_DISABLE = 0xF6BB

N_REFERENCE_DBM = -20.5  # attenuation 0.5 dB with the N socket's 20 dB pad
TRIM_DB_PER_COUNT_TOP = 0.01
TRIM_DB_PER_COUNT_RISE = 1.12  # per dB down: the DAC value falls a bit faster than the level
TRIM_GAIN_LIMITS = (0.002, 0.1)
STEP_DB_PER_COUNT = 0.1
STEP_OFFSET_LIMIT = 20
STEP_POSITION_DB = 5  # the 10 dB steps are measured in the middle of each step
PAD_ATTENUATIONS_DB = (3.5, 5.5, 7.5)  # where pad compares the sockets: no attenuator in, away from the ends
SETTLE_S = 0.6

# The frequency response: denser at the bottom, where the response falls fast.
RESPONSE_MHZ = [0.4, 0.45, 0.5, 0.6, 0.7, 0.8, 1, 1.2, 1.5, 2, 2.5, 3, 4, 5, 7, 10, 15, 20, 30, 40, 50,
                70, 100, 150, 200, 250, 300, 350, 400, 450, 500, 550, 600, 650, 700, 750, 800, 850, 900,
                950, 1000]
RESPONSE_REFERENCE_MHZ = 300.0
RESPONSE_LIMIT = 2000      # 0.01 dB, as the firmware takes
RESPONSE_MAX_POINTS = 64
RESPONSE_FREQ_SETTLE_S = 2.5  # the generator's frequency swings by some kHz for up to 2.3 s after a hop
FA_LINE_LIMIT = 110        # characters of one line of FA points

# Analyser settings for the step measurement: name, attenuation, preamplifier, reference level,
# resolution bandwidth, sweeps and the levels (at the analyser) it is used for. The ranges overlap so
# that steps measured in both link them, and each ends well above its noise: 25 dB scatter by 0.2 dB.
ANALYSER_RANGES = [
    ("20 dB attenuation", 20, 0, 0, 1e3, 4, (-60.0, 10.0)),
    ("0 dB attenuation", 0, 0, -30, 1e3, 4, (-80.0, -30.0)),
    ("preamplifier", 0, 1, -50, 100, 20, (-140.0, -60.0)),
]


class Analyser:
    """A SCPI spectrum analyser on a raw socket (port 5025)."""

    SAVED = (':SENS:FREQ:CENT', ':SENS:FREQ:SPAN', ':SENS:BAND:RES', ':SENS:BAND:VID', ':SENS:POW:GAIN',
             ':SENS:POW:ATT', ':DISP:WIND:TRAC:Y:RLEV:OFFS', ':DISP:WIND:TRAC:Y:RLEV', ':TRAC1:MODE',
             ':SENS:DET:TRAC1', ':OUTP:STAT')

    def __init__(self, address):
        host, _, port = address.partition(':')
        try:
            self.sock = socket.create_connection((host, int(port or 5025)), timeout=10)
        except OSError as error:
            raise Failure(f"no analyser at {address}: {error}")
        self.buffer = b''
        self.saved = {key: self.query(key + '?') for key in self.SAVED}

    def write(self, command):
        self.sock.sendall((command + '\n').encode('ascii'))

    def query(self, command):
        self.write(command)
        while b'\n' not in self.buffer:
            try:
                data = self.sock.recv(65536)
            except socket.timeout:
                raise Failure(f"the analyser did not answer {command}")
            if not data:
                raise Failure("the analyser closed the connection")
            self.buffer += data
        line, self.buffer = self.buffer.split(b'\n', 1)
        return line.decode('latin-1').strip()

    def setup(self, mhz, attenuation, preamp, reference, rbw=1e3):
        for command in (':OUTP:STAT 0', ':TRAC1:MODE WRIT', ':SENS:DET:TRAC1 POS',
                        f':SENS:FREQ:CENT {mhz * 1e6:.0f}', f':SENS:FREQ:SPAN {20 * rbw:g}',
                        f':SENS:BAND:RES {rbw:g}', f':SENS:BAND:VID {rbw / 10:g}',
                        f':SENS:POW:GAIN {preamp}', f':SENS:POW:ATT {attenuation}',
                        ':DISP:WIND:TRAC:Y:RLEV:OFFS 0',  # one set for a pad would shift every reading
                        f':DISP:WIND:TRAC:Y:RLEV {reference}'):
            self.write(command)
        if (round(float(self.query(':SENS:POW:ATT?'))) != attenuation
                or abs(float(self.query(':SENS:FREQ:CENT?')) - mhz * 1e6) > 1):
            raise Failure("the analyser did not take the settings")

    def level(self, sweeps=3):
        """The carrier peak in dBm, from a few sweeps averaged in power point by point."""
        sweep_s = float(self.query(':SENS:SWE:TIME?'))
        total = []
        for _ in range(sweeps):
            time.sleep(sweep_s * 1.3 + 0.1)
            trace = [float(x) for x in self.query(':TRAC1:DATA?').replace(';', ',').split(',') if x.strip()]
            power = [10 ** (x / 10) for x in trace]
            total = [a + b for a, b in zip(total, power)] if total else power
        return 10 * math.log10(max(total) / sweeps)

    def close(self):
        for key, value in self.saved.items():
            self.write(f'{key} {value}')
        self.query(':SENS:FREQ:CENT?')  # wait; *OPC? can hang the remote control of a Siglent
        self.sock.close()


class Generator:
    """The 2955 as a signal generator."""

    def __init__(self, instrument, mhz):
        self.instrument = instrument
        self.mhz = mhz
        self.bnc = None

    def command(self, text, pause=0.3):
        self.instrument.send(text, pause)

    def reading(self, number):
        lines = self.instrument.ask(f'RD{number}')
        self.command('PG', 0.1)
        return lines[0] if lines else ''

    def start(self, bnc):
        self.command('RX', 1.0)
        self.command('IP0' if bnc else 'IP1', 0.8)
        self.command('MD0')
        self.command(f'RGFR{self.mhz:g}MZ', 0.8)  # RG first, or the original ignores FR and LV
        self.bnc = bnc

    def set_level(self, dbm):
        self.command(f'RGLV{dbm:.1f}DM', SETTLE_S)
        self.check_level(dbm)

    def step_down(self, expected_dbm):
        self.command('LD', SETTLE_S)
        self.check_level(expected_dbm)

    def set_increment_1db(self):
        self.command('RGLVDI1DB')

    def check_level(self, dbm):
        shown = self.reading(28).replace('dBm', '').strip()
        try:
            ok = abs(float(shown) - dbm) < 0.05
        except ValueError:
            ok = False
        if not ok:
            raise Failure(f"the 2955 shows {shown!r} instead of {dbm:.1f} dBm")


class ResponseTable:
    """The frequency response table in the flash of the RP2350 board (new firmware only)."""

    def __init__(self, instrument):
        self.instrument = instrument

    def status(self):
        """State, number of points, stored and present fingerprint."""
        lines = self.instrument.ask('FQ')
        self.instrument.send('PG', 0.1)
        if not lines:
            raise Failure("the instrument does not answer FQ: is the new firmware running?")
        fields = lines[0].split(',')
        if len(fields) != 4:
            raise Failure(f"unexpected answer to FQ: {lines[0]!r}")
        return fields[0], int(fields[1]), fields[2], fields[3]

    def points(self):
        state, count, _, _ = self.status()
        result = []
        for n in range(1, count + 1):
            lines = self.instrument.ask(f'FQ{n}')
            if not lines:
                raise Failure(f"no answer to FQ{n}")
            khz, correction = (int(x) for x in lines[0].split(','))
            result.append((khz, correction))
        return state, result

    def enable(self, on):
        self.instrument.send('FO1' if on else 'FO0', 0.5)

    def save(self, path):
        state, count, stored, present = self.status()
        _, points = self.points()
        with open(path, 'x') as out:
            out.write(f"# frequency response table: {state}, {count} points, fingerprint {stored},"
                      f" this instrument {present}\n# kHz,correction in 0.01 dB\n")
            out.writelines(f"{khz},{correction}\n" for khz, correction in points)
        print(f"Saved the table ({state}, {count} points) to {path}")

    def write(self, points):
        if self.instrument.peek([STORE_DISABLE]) != [0]:
            raise Failure("memory writes are blocked (F6BB not 0). Send SE yourself if you want them.")
        self.instrument.send('FN', 0.1)
        line = ''
        for khz, correction in points:
            item = f"{khz},{correction}"
            if line and len(line) + len(item) + 1 > FA_LINE_LIMIT:
                self.instrument.send('FA' + line, 0.1)
                line = ''
            line += (',' if line else '') + item
        self.instrument.send('FA' + line, 0.1)
        self.instrument.send(f'FW{len(points)}', 1.0)  # everything stands still while the flash is written
        state, stored = self.points()
        if state != 'ACTIVE' or stored != points:
            raise Failure(f"the table did not arrive: {state}, {len(stored)} points read back")


def ask_yes(question):
    return input(f"{question} Type YES: ") == 'YES'


def signed(byte):
    return byte - 256 if byte > 127 else byte


def read_calibration(instrument):
    offsets = instrument.peek(range(STEP_OFFSET, STEP_OFFSET + STEPS))
    trims = [signed(b) for b in instrument.peek(range(DB_TRIM, DB_TRIM + TRIMS))]
    return offsets, trims


def measure_positions(generator, analyser, loss):
    """The level error of each 1 dB position at the N socket, as in the manual."""
    analyser.setup(generator.mhz, 20, 0, 0)
    generator.start(bnc=False)
    generator.set_level(N_REFERENCE_DBM)
    generator.set_increment_1db()
    errors = []
    for position in range(TRIMS):
        nominal = N_REFERENCE_DBM - position
        if position:
            generator.step_down(nominal)
        measured = analyser.level() + loss
        errors.append(measured - nominal)
        print(f"  {nominal:6.1f} dBm  measured {measured:7.2f} dBm  error {errors[-1]:+5.2f} dB", flush=True)
    return errors


def measure_steps(generator, analyser, loss):
    """The level error of each 10 dB step at the BNC socket, linked across analyser settings."""
    generator.start(bnc=True)
    nominals = [-(10 * step + STEP_POSITION_DB + 0.5) for step in range(STEPS)]
    readings = {}
    for name, attenuation, preamp, reference, rbw, sweeps, (low, high) in ANALYSER_RANGES:
        members = [step for step, level in enumerate(nominals) if low <= level <= high]
        if not members:
            continue
        print(f"  analyser: {name}")
        analyser.setup(generator.mhz, attenuation, preamp, reference, rbw)
        for step in members:
            generator.set_level(nominals[step])
            readings[(name, step)] = analyser.level(sweeps) + loss
            print(f"    step {step:2d}  {nominals[step]:7.1f} dBm  measured {readings[(name, step)]:8.2f} dBm",
                  flush=True)
    # Shift each analyser setting onto the one before, through the steps both measured.
    shift = {ANALYSER_RANGES[0][0]: 0.0}
    for (before, *_), (name, *_) in zip(ANALYSER_RANGES, ANALYSER_RANGES[1:]):
        common = [s for s in range(STEPS) if (before, s) in readings and (name, s) in readings]
        if not common:
            raise Failure(f"no step was measured both with {before} and with {name}")
        shift[name] = shift[before] + sum(readings[(before, s)] - readings[(name, s)] for s in common) / len(common)
        print(f"  {name} reads {-shift[name]:+.2f} dB against {ANALYSER_RANGES[0][0]}")
    errors = []
    for step in range(STEPS):
        name = next(n for n, *_ in ANALYSER_RANGES if (n, step) in readings)  # the least sensitive
        errors.append(readings[(name, step)] + shift[name] - nominals[step])
    return errors


def trim_gain(position):
    return TRIM_DB_PER_COUNT_TOP * TRIM_DB_PER_COUNT_RISE ** position


def propose_trims(trims, errors, gains):
    return [max(-128, min(127, trim - round(error / gain))) for trim, error, gain in zip(trims, errors, gains)]


def propose_offsets(offsets, errors):
    return [max(0, min(STEP_OFFSET_LIMIT, offset + round(error / STEP_DB_PER_COUNT)))
            for offset, error in zip(offsets, errors)]


def save_backup(instrument, path):
    print("Saving the EEPROM first ...")
    save_image(path, read_twice(instrument))


def write_bytes(instrument, address, values):
    if instrument.peek([STORE_DISABLE]) != [0]:
        raise Failure("memory writes are blocked (F6BB not 0). Send SE yourself if you want them.")
    write_checked(instrument, address, [v & 0xFF for v in values])
    instrument.send('RX', 1.0)  # the original applies new level data only when RX is entered


def print_table(title, labels, old, new, errors):
    print(f"\n{title}")
    for label, a, b, error in zip(labels, old, new, errors):
        mark = '' if a == b else '  <-'
        print(f"  {label:>10}  error {error:+5.2f} dB  {a:4d} -> {b:4d}{mark}")


def cmd_r32(generator, analyser, args):
    analyser.setup(generator.mhz, 20, 0, 0)
    generator.start(bnc=False)
    generator.set_level(N_REFERENCE_DBM)
    print(f"Adjust R32 on AB6 for {N_REFERENCE_DBM} dBm. Ctrl-C ends.")
    while True:
        measured = analyser.level(sweeps=1) + args.loss
        print(f"\r  {measured:7.2f} dBm  error {measured - N_REFERENCE_DBM:+5.2f} dB   ", end='', flush=True)


def cmd_measure(generator, analyser, args):
    rows = []
    if not args.steps_only:
        print("1 dB positions, N socket:")
        for position, error in enumerate(measure_positions(generator, analyser, args.loss)):
            rows.append(f"position,{position},{N_REFERENCE_DBM - position:.1f},{error:.3f}")
    if args.steps and not args.steps_only:
        input("Move the analyser cable from the N socket to the BNC socket, then press Enter.")
    if args.steps or args.steps_only:
        print("10 dB steps, BNC socket:")
        for step, error in enumerate(measure_steps(generator, analyser, args.loss)):
            rows.append(f"step,{step},{-(10 * step + STEP_POSITION_DB + 0.5):.1f},{error:.3f}")
    if args.out:
        with open(args.out, 'x') as out:
            out.write(f"# {args.mhz:g} MHz, loss {args.loss:.2f} dB\nkind,index,nominal_dbm,error_db\n")
            out.write('\n'.join(rows) + '\n')
        print(f"Written {args.out}")


def cmd_trim(generator, analyser, args):
    instrument = generator.instrument
    _, trims = read_calibration(instrument)
    save_backup(instrument, args.save or time.strftime('eeprom_before_trim_%Y%m%d_%H%M%S.bin'))
    gains = [trim_gain(p) for p in range(TRIMS)]
    errors = measure_positions(generator, analyser, args.loss)
    for round_number in range(1, args.rounds + 1):
        new = propose_trims(trims, errors, gains)
        labels = [f"{N_REFERENCE_DBM - p:.1f} dBm" for p in range(TRIMS)]
        print_table(f"Round {round_number}: trims F70C-F716", labels, trims, new, errors)
        if new == trims:
            print("Nothing to change.")
            return
        if not ask_yes(f"Write {sum(a != b for a, b in zip(trims, new))} trims?"):
            print("Nothing was written.")
            return
        write_bytes(instrument, DB_TRIM, new)
        before, errors = errors, measure_positions(generator, analyser, args.loss)
        for p in range(TRIMS):
            if new[p] != trims[p]:
                gain = (before[p] - errors[p]) / (new[p] - trims[p])
                if TRIM_GAIN_LIMITS[0] <= gain <= TRIM_GAIN_LIMITS[1]:
                    gains[p] = gain  # learned: dB per count at this position
        trims = new
        print("Worst error now %+.2f dB" % max(errors, key=abs))
        if max(abs(e) for e in errors) < args.tolerance:
            return


def cmd_steps(generator, analyser, args):
    instrument = generator.instrument
    offsets, _ = read_calibration(instrument)
    save_backup(instrument, args.save or time.strftime('eeprom_before_steps_%Y%m%d_%H%M%S.bin'))
    input("The analyser cable goes to the BNC socket. Press Enter when it does.")
    errors = measure_steps(generator, analyser, args.loss)
    new = propose_offsets(offsets, errors)
    print_table("Step offsets F700-F70B", [f"step {s}" for s in range(STEPS)], offsets, new, errors)
    if any(b in (0, STEP_OFFSET_LIMIT) and a != b for a, b in zip(offsets, new)):
        print("A step reached the end of its range: adjust R32 or check the attenuator first.")
    if new == offsets or not ask_yes("Write the step offsets?"):
        print("Nothing was written.")
        return
    write_bytes(instrument, STEP_OFFSET, new)
    print("Measuring again:")
    errors = measure_steps(generator, analyser, args.loss)
    print("Worst step error now %+.2f dB" % max(errors, key=abs))


def cmd_pad(generator, analyser, args):
    instrument = generator.instrument
    stored = instrument.peek([N_PAD])[0]
    in_use = stored if N_PAD_RANGE[0] <= stored <= N_PAD_RANGE[1] else N_PAD_NOMINAL
    save_backup(instrument, args.save or time.strftime('eeprom_before_pad_%Y%m%d_%H%M%S.bin'))
    means = {}
    for bnc, name, loss in ((True, 'BNC', 0), (False, 'N', N_PAD_NOMINAL / 10)):
        input(f"The analyser cable goes to the {name} socket. Press Enter when it does.")
        analyser.setup(generator.mhz, 20, 0, 0)
        generator.start(bnc=bnc)
        errors = []
        for attenuation in PAD_ATTENUATIONS_DB:
            generator.set_level(-attenuation - loss)
            errors.append(analyser.level() + args.loss + attenuation + loss)
        means[name] = sum(errors) / len(errors)
        print(f"  {name}: error {means[name]:+.2f} dB ({min(errors):+.2f} to {max(errors):+.2f})")
    new = in_use + round((means['BNC'] - means['N']) * 10)
    print(f"Pad of the N socket: {in_use / 10:.1f} dB in use (F694 = {stored}), measured {new / 10:.1f} dB")
    if not N_PAD_RANGE[0] <= new <= N_PAD_RANGE[1]:
        raise Failure("that is too far from 20 dB: check the cables first")
    if new == stored or not ask_yes(f"Write F694 = {new}?"):
        print("Nothing was written.")
        return
    write_bytes(instrument, N_PAD, [new])
    print("Written. It acts from the next level change on.")


def cable_loss(path):
    """A function MHz -> dB from a CSV file of "MHz,loss" lines, interpolated linearly."""
    if not path:
        return lambda mhz: 0.0
    rows = []
    with open(path) as f:
        for line in f:
            line = line.split('#')[0].strip()
            if line:
                mhz, loss = (float(x) for x in line.split(',')[:2])
                rows.append((mhz, loss))
    rows.sort()
    if not rows:
        raise Failure(f"no values in {path}")

    def loss(mhz):
        if mhz <= rows[0][0]:
            return rows[0][1]
        for (f0, l0), (f1, l1) in zip(rows, rows[1:]):
            if mhz <= f1:
                return l0 + (l1 - l0) * (mhz - f0) / (f1 - f0)
        return rows[-1][1]
    return loss


def response_frequencies(args):
    chosen = [f for f in RESPONSE_MHZ if args.min_mhz <= f <= args.max_mhz]
    if len(chosen) < 2:
        raise Failure("fewer than two frequencies between --min-mhz and --max-mhz")
    return chosen


def measure_response(generator, analyser, args, frequencies):
    """The level at the N socket at each frequency, in dB against the mean of two readings at 300 MHz,
    one before and one after."""
    loss = cable_loss(args.cable)
    generator.start(bnc=False)
    generator.set_level(N_REFERENCE_DBM)

    def level_at(mhz):
        generator.command(f'RGFR{mhz:g}MZ', RESPONSE_FREQ_SETTLE_S)
        analyser.setup(mhz, 20, 0, 0)
        return analyser.level() + args.loss + loss(mhz)

    first = level_at(RESPONSE_REFERENCE_MHZ)
    print(f"  {RESPONSE_REFERENCE_MHZ:7.2f} MHz  {first:7.2f} dBm  (reference)", flush=True)
    measured = {}
    for mhz in frequencies:
        measured[mhz] = level_at(mhz)
        print(f"  {mhz:7.2f} MHz  {measured[mhz]:7.2f} dBm  {measured[mhz] - first:+6.2f} dB", flush=True)
    last = level_at(RESPONSE_REFERENCE_MHZ)
    print(f"  {RESPONSE_REFERENCE_MHZ:7.2f} MHz  {last:7.2f} dBm  (reference again)")
    if abs(last - first) > 0.1:
        print(f"Warning: the level at {RESPONSE_REFERENCE_MHZ:g} MHz drifted by {last - first:+.2f} dB.")
    reference = (first + last) / 2
    print(f"Level at {RESPONSE_REFERENCE_MHZ:g} MHz: {reference:.2f} dBm, set {N_REFERENCE_DBM} dBm")
    return {mhz: level - reference for mhz, level in measured.items()}


def write_response_csv(path, deviations, note):
    with open(path, 'x') as out:
        out.write(f"# {note}\nMHz,deviation_db\n")
        out.writelines(f"{mhz:g},{dev:.3f}\n" for mhz, dev in sorted(deviations.items()))
    print(f"Written {path}")


def cmd_measure_response(generator, analyser, args):
    table = ResponseTable(generator.instrument)
    state, count, _, _ = table.status()
    print(f"Frequency response table: {state}, {count} points" + (", switched off for this" if args.off else ''))
    if args.off:
        table.enable(False)
    try:
        deviations = measure_response(generator, analyser, args, response_frequencies(args))
    finally:
        if args.off:
            table.enable(True)
    worst = max(deviations, key=lambda f: abs(deviations[f]))
    print(f"Largest deviation from {RESPONSE_REFERENCE_MHZ:g} MHz: {deviations[worst]:+.2f} dB at {worst:g} MHz")
    if args.out:
        write_response_csv(args.out, deviations, f"table {state}{' (off)' if args.off else ''}, {count} points")


def propose_response(deviations):
    points = []
    for mhz, deviation in sorted(deviations.items()):
        correction = max(-RESPONSE_LIMIT, min(RESPONSE_LIMIT, round(-deviation * 100)))
        if mhz == RESPONSE_REFERENCE_MHZ:
            correction = 0  # by definition; the reading there scatters a little
        points.append((round(mhz * 1000), correction))
    return points


def cmd_response(generator, analyser, args):
    instrument = generator.instrument
    table = ResponseTable(instrument)
    state, count, _, _ = table.status()
    print(f"Frequency response table now: {state}, {count} points. It is switched off for the measurement.")
    frequencies = response_frequencies(args)
    if len(frequencies) > RESPONSE_MAX_POINTS:
        raise Failure(f"more than {RESPONSE_MAX_POINTS} frequencies")
    table.enable(False)
    try:
        deviations = measure_response(generator, analyser, args, frequencies)
    finally:
        table.enable(True)
    points = propose_response(deviations)
    print("\nProposed table (correction raises the level):")
    for khz, correction in points:
        print(f"  {khz / 1000:8.3f} MHz  {correction / 100:+6.2f} dB")
    if abs(points[-1][1]) >= 30:
        print(f"Note: above {points[-1][0] / 1000:g} MHz there is no correction, so the level steps by"
              f" {points[-1][1] / 100:+.2f} dB there.")
    if not ask_yes(f"Write this table of {len(points)} points into the flash of the board?"):
        print("Nothing was written.")
        return
    table.save(args.save or time.strftime('response_before_%Y%m%d_%H%M%S.csv'))
    table.write(points)
    print("Written. Measuring again with the table:")
    after = measure_response(generator, analyser, args, frequencies)
    worst = max(after, key=lambda f: abs(after[f]))
    print(f"Largest deviation now {after[worst]:+.2f} dB at {worst:g} MHz")


def cmd_save_response(generator, analyser, args):
    ResponseTable(generator.instrument).save(args.file)


def main():
    parser = argparse.ArgumentParser(description="RF generator level calibration for the Marconi 2955")
    parser.add_argument('--analyser', metavar='HOST[:PORT]', help="SCPI spectrum analyser (all but save-response)")
    parser.add_argument('--port', default='/dev/ttyACM0', help="serial port of the adapter (default: %(default)s)")
    parser.add_argument('--address', type=int, default=6, help="GPIB address of the 2955 (default: %(default)s)")
    parser.add_argument('--mhz', type=float, default=300.0, help="frequency (default: %(default)s, as the manual)")
    parser.add_argument('--loss', type=float, default=0.0, help="cable loss in dB, added to the readings")
    commands = parser.add_subparsers(dest='command', required=True)
    commands.add_parser('r32', help="live level for adjusting R32").set_defaults(action=cmd_r32)
    command = commands.add_parser('measure', help="measure only")
    command.add_argument('--steps', action='store_true', help="also the 10 dB steps, at the BNC socket")
    command.add_argument('--steps-only', action='store_true', help="only the 10 dB steps, at the BNC socket")
    command.add_argument('--out', help="CSV file for the results (must not exist)")
    command.set_defaults(action=cmd_measure)
    command = commands.add_parser('trim', help="calibrate the 1 dB trims")
    command.add_argument('--rounds', type=int, default=3)
    command.add_argument('--tolerance', type=float, default=0.05, help="dB (default: %(default)s)")
    command.add_argument('--save', metavar='FILE', help="EEPROM backup file")
    command.set_defaults(action=cmd_trim)
    command = commands.add_parser('steps', help="calibrate the 10 dB step offsets")
    command.add_argument('--save', metavar='FILE', help="EEPROM backup file")
    command.set_defaults(action=cmd_steps)
    command = commands.add_parser('pad', help="calibrate the pad of the N socket (new firmware)")
    command.add_argument('--save', metavar='FILE', help="EEPROM backup file")
    command.set_defaults(action=cmd_pad)
    for name, text in (('measure-response', "measure the frequency response only, with the table as it is"),
                       ('response', "measure the frequency response and write a new table")):
        command = commands.add_parser(name, help=text)
        command.add_argument('--max-mhz', type=float, default=1000.0,
                             help="last frequency, and the end of the table (default: %(default)s)")
        command.add_argument('--min-mhz', type=float, default=0.4, help="first frequency (default: %(default)s)")
        command.add_argument('--cable', metavar='CSV', help="cable loss over frequency: lines of MHz,dB")
        if name == 'response':
            command.add_argument('--save', metavar='FILE', help="backup of the old table (default: a new"
                                 " response_before_DATE.csv here)")
            command.set_defaults(action=cmd_response)
        else:
            command.add_argument('--off', action='store_true', help="switch the table off while measuring")
            command.add_argument('--out', help="CSV file for the results (must not exist)")
            command.set_defaults(action=cmd_measure_response)
    command = commands.add_parser('save-response', help="save the frequency response table to a file")
    command.add_argument('file', help="CSV file (must not exist)")
    command.set_defaults(action=cmd_save_response)
    args = parser.parse_args()
    if args.command != 'save-response' and not args.analyser:
        parser.error("--analyser is needed for this command")

    instrument = analyser = None
    try:
        if args.command != 'save-response':
            analyser = Analyser(args.analyser)
        instrument = Instrument(args.port, args.address)
        args.action(Generator(instrument, args.mhz), analyser, args)
        return 0
    except Failure as failure:
        print(f"\nError: {failure}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        print("\nStopped", file=sys.stderr)
        return 1
    finally:
        if analyser:
            analyser.close()
        if instrument:
            instrument.close()


if __name__ == '__main__':
    sys.exit(main())
