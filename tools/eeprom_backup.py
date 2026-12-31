#!/usr/bin/env python3
"""Backs up and restores the EEPROM (IC13, F000-F7FF) of a Marconi 2955 over GPIB.

The EEPROM holds the calibration data, the STORE slots and the parameters. The image file has
2048 bytes and is the same as one read from the chip with a programmer.

    eeprom_backup.py backup FILE       read the EEPROM twice, compare, write FILE
    eeprom_backup.py diff FILE         show where the instrument differs from FILE
    eeprom_backup.py restore FILE      write the bytes that differ back to the instrument

backup and diff only read. restore saves the present contents first, shows what it will change
and asks before it writes. With --calibration-only it leaves slots and parameters alone.
Meanwhile the screen of the instrument shows only a message.

Needs an AR488 or compatible GPIB adapter, or the USB serial port of the RP2350 board. Linux only,
no further packages. See docs/gpib.md for the commands.
"""
import argparse
import os
import select
import sys
import termios
import time

EEPROM_START = 0xF000
EEPROM_SIZE = 0x800
SLOT_SIZE = 45
STORE_DISABLE = 0xF6BB  # non-zero: the instrument refuses memory writes

# First address, last address, name, calibration data?
AREAS = [
    (0xF000, 0xF680, "settings slot", False),
    (0xF681, 0xF68C, "RF directional power head constants", True),
    (0xF68D, 0xF690, "external attenuator (new firmware)", False),
    (0xF691, 0xF692, "AF generator attenuator (new firmware)", False),
    (0xF693, 0xF693, "power-on recall (new firmware)", False),
    (0xF694, 0xF694, "level, pad of the N socket (new firmware)", True),
    (0xF697, 0xF69B, "tone decoder, by tone standard", False),
    (0xF69C, 0xF6B7, "power meter correction, low bands", True),
    (0xF6B8, 0xF6BB, "parameters", False),
    (0xF6BC, 0xF6BE, "last self test failures", False),
    (0xF6BF, 0xF6D4, "extra power meter correction", True),
    (0xF6DD, 0xF6DF, "parameters", False),
    (0xF6E0, 0xF6FF, "user-defined tones", False),
    (0xF700, 0xF70B, "level, 10 dB steps", True),
    (0xF70C, 0xF716, "level, 1 dB trim", True),
    (0xF717, 0xF722, "AM tracking", True),
    (0xF723, 0xF7A6, "FM tracking", True),
    (0xF7A7, 0xF7A9, "options and accessories", False),
    (0xF7AA, 0xF7FF, "power meter correction, high bands", True),
]

# The instrument's input buffer takes 126 characters with the LF, and an AR488 takes 127.
READS_PER_LINE = 12
# A DU command in the original firmware counts up only the low byte of the address, so it must not
# cross a 256 byte page. Blocks of 16 aligned bytes never do, and they fit into one line.
WRITE_BLOCK = 16
EEPROM_WRITE_S = 0.010  # per byte
SCREEN_COLS = 40
MESSAGE_ROW = 15
ATTEMPTS = 3


class Failure(Exception):
    pass


class Instrument:
    """The instrument behind an AR488 adapter."""

    def __init__(self, port, address):
        try:
            self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
        except OSError as error:
            raise Failure(f"cannot open {port}: {error.strerror}")
        mode = termios.tcgetattr(self.fd)
        mode[0] = mode[1] = mode[3] = 0
        mode[2] = termios.CS8 | termios.CREAD | termios.CLOCAL | termios.HUPCL  # closing the port drops DTR
        mode[4] = mode[5] = termios.B115200
        mode[6][termios.VMIN] = mode[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, mode)
        self.pending = b""
        self.message_shown = False
        self.find_adapter(port)
        for setting in ("++auto 0", f"++addr {address}", "++eos 2", "++eoi 0", "++eot_enable 0"):
            self.send(setting)

    def find_adapter(self, port):
        # Some adapters restart when the port is opened.
        for _ in range(5):
            self.flush()
            self.send("++ver")
            if self.read_line(1.0):
                # The answers to the earlier tries may still follow.
                while self.read_line(0.5) is not None:
                    pass
                return
        raise Failure(f"no GPIB adapter answers on {port}")

    def close(self):
        if self.message_shown:
            self.send("ESRS", 0.3)  # the normal screen again
        self.send("++loc")
        termios.tcdrain(self.fd)
        os.close(self.fd)

    def flush(self):
        time.sleep(0.05)
        termios.tcflush(self.fd, termios.TCIFLUSH)
        self.pending = b""

    def send(self, text, pause=0.02):
        os.write(self.fd, (text + "\r").encode("ascii"))
        time.sleep(pause)  # an adapter has no handshake on the serial side

    def read_line(self, timeout):
        """One line without its end, or None if it does not arrive in time."""
        end = time.monotonic() + timeout
        while b"\n" not in self.pending:
            left = end - time.monotonic()
            if left <= 0 or not select.select([self.fd], [], [], left)[0]:
                return None
            self.pending += os.read(self.fd, 256)
        line, self.pending = self.pending.split(b"\n", 1)
        return line.decode("latin-1").strip()

    def ask(self, command, answers=1):
        """Sends a command and returns its answer lines, fewer if some do not arrive."""
        self.send(command, 0.05)
        lines = []
        end = time.monotonic() + 3.0
        while len(lines) < answers and time.monotonic() < end:
            self.send("++read eoi", 0)  # the answer is the handshake
            line = self.read_line(2.0)
            if line is None:
                break
            if line:  # an empty line: the instrument has no answer ready yet
                lines.append(line)
                end = time.monotonic() + 3.0
        return lines

    def peek(self, addresses):
        """The bytes at these addresses."""
        command = "".join(f"PE{address}" for address in addresses)
        for _ in range(ATTEMPTS):
            lines = self.ask(command, len(addresses))
            if len(lines) == len(addresses) and all(line.isdigit() and int(line) < 256 for line in lines):
                return [int(line) for line in lines]
            self.send("PG")  # drop what is left of the answer
            time.sleep(0.3)
            self.flush()
        raise Failure(f"no valid answer to {command[:7]}... (got {lines}). "
                      "Is the instrument on, and is the GPIB address right?")

    def show(self, text):
        """Blanks the instrument's screen, except for this message."""
        self.message_shown = True
        # ES allows output, SP stops the GPIB indicators, CS clears, WR writes, DS stops all output.
        self.send(f"ESSPCSWR{(SCREEN_COLS - len(text)) // 2},{MESSAGE_ROW},{text}")
        self.send("DS", 0.3)

    def poke(self, address, values):
        self.send(f"DU{address}," + ",".join(str(value) for value in values))
        time.sleep(0.1 + EEPROM_WRITE_S * len(values))


def read_eeprom(instrument, title):
    image = bytearray()
    while len(image) < EEPROM_SIZE:
        count = min(READS_PER_LINE, EEPROM_SIZE - len(image))
        first = EEPROM_START + len(image)
        image += bytes(instrument.peek(range(first, first + count)))
        print(f"\r{title}: {100 * len(image) // EEPROM_SIZE} %", end="", flush=True)
    print()
    return bytes(image)


def read_twice(instrument):
    first = read_eeprom(instrument, "Reading")
    second = read_eeprom(instrument, "Reading again")
    if first != second:
        places = [f"{EEPROM_START + i:04X}" for i in range(EEPROM_SIZE) if first[i] != second[i]]
        raise Failure(f"the two readings differ at {' '.join(places[:20])}. Nothing was saved.")
    if len(set(first)) == 1:
        raise Failure(f"every byte reads {first[0]:02X}. This is not a 2955 EEPROM.")
    return first


def load_image(path):
    try:
        with open(path, "rb") as source:
            image = source.read()
    except OSError as error:
        raise Failure(f"cannot read {path}: {error.strerror}")
    if len(image) != EEPROM_SIZE:
        raise Failure(f"{path} has {len(image)} bytes, an EEPROM image has {EEPROM_SIZE}")
    if len(set(image)) == 1:
        raise Failure(f"{path} is empty: every byte is {image[0]:02X}")
    return image


def save_image(path, image):
    try:
        with open(path, "xb") as target:  # never replaces a file
            target.write(image)
    except OSError as error:
        raise Failure(f"cannot write {path}: {error.strerror}")
    print(f"Saved {path}")


def area_of(address):
    for first, last, name, calibration in AREAS:
        if first <= address <= last:
            if name == "settings slot":
                name = f"{name} {(address - EEPROM_START) // SLOT_SIZE + 1}"
            return name, calibration
    return "not used", False


def differences(present, wanted, calibration_only=False):
    return [EEPROM_START + i for i in range(EEPROM_SIZE) if present[i] != wanted[i]
            and (not calibration_only or area_of(EEPROM_START + i)[1])]


def print_differences(addresses, present, wanted):
    areas = {}
    for address in addresses:
        areas.setdefault(area_of(address), []).append(address)
    for (name, calibration), members in areas.items():
        print(f"{name}{' (calibration)' if calibration else ''}: {len(members)} bytes")
        for address in members:
            i = address - EEPROM_START
            print(f"  {address:04X}  instrument {present[i]:02X}  file {wanted[i]:02X}")


def write_blocks(addresses, image):
    """Runs of neighbouring addresses, each within one aligned block: (address, values)."""
    blocks = []
    for address in addresses:
        value = image[address - EEPROM_START]
        if blocks and address == blocks[-1][0] + len(blocks[-1][1]) and address % WRITE_BLOCK:
            blocks[-1][1].append(value)
        else:
            blocks.append((address, [value]))
    return blocks


def write_checked(instrument, address, values):
    instrument.poke(address, values)
    if instrument.peek(range(address, address + len(values))) != values:
        raise Failure(f"the bytes from {address:04X} on did not take the new values. "
                      "Does this firmware refuse EEPROM writes?")


def backup(instrument, args):
    instrument.show("EEPROM BACKUP IN PROGRESS")
    save_image(args.file, read_twice(instrument))


def diff(instrument, args):
    wanted = load_image(args.file)
    instrument.show("EEPROM COMPARE IN PROGRESS")
    present = read_twice(instrument)
    addresses = differences(present, wanted)
    if not addresses:
        print(f"The instrument and {args.file} are the same.")
        return 0
    print_differences(addresses, present, wanted)
    return 1


def restore(instrument, args):
    wanted = load_image(args.file)
    instrument.show("EEPROM BACKUP IN PROGRESS")
    present = read_twice(instrument)
    addresses = differences(present, wanted, args.calibration_only)
    if not addresses:
        print("Nothing to write: the instrument already holds this data.")
        return
    saved = args.save or time.strftime("eeprom_before_restore_%Y%m%d_%H%M%S.bin")
    save_image(saved, present)
    print_differences(addresses, present, wanted)
    print(f"\n{len(addresses)} bytes will be written to the instrument. Do not switch it off meanwhile.")
    instrument.show("CONFIRM THE RESTORE AT THE COMPUTER")
    if input("Type YES to write: ") != "YES":
        raise Failure("cancelled, nothing was written")
    instrument.show("WRITING EEPROM - DO NOT SWITCH OFF")

    expected = bytearray(present)
    for address in addresses:
        expected[address - EEPROM_START] = wanted[address - EEPROM_START]
    lock = expected[STORE_DISABLE - EEPROM_START]
    try:
        # With the lock set, the instrument would take the numbers of a DU as key presses.
        if present[STORE_DISABLE - EEPROM_START]:
            instrument.send("SE")
            time.sleep(0.1)
            if instrument.peek([STORE_DISABLE]) != [0]:
                raise Failure("SE did not allow memory writes")
        for address, values in write_blocks([a for a in addresses if a != STORE_DISABLE], wanted):
            print(f"Writing {address:04X}, {len(values)} bytes")
            write_checked(instrument, address, values)
        if lock:
            write_checked(instrument, STORE_DISABLE, [lock])
        wrong = differences(read_eeprom(instrument, "Checking"), expected)
        if wrong:
            raise Failure("wrong contents at " + " ".join(f"{address:04X}" for address in wrong[:20]))
    except (Failure, KeyboardInterrupt) as error:
        raise Failure(f"{error or 'interrupted'}\nThe restore is NOT complete. "
                      f"The contents from before are in {saved}.")
    print("Restored and checked. Switch the instrument off and on, so that it uses the new data.")


def main():
    parser = argparse.ArgumentParser(description="EEPROM backup and restore for the Marconi 2955 over GPIB")
    parser.add_argument("--port", default="/dev/ttyACM0", help="serial port of the adapter (default: %(default)s)")
    parser.add_argument("--address", type=int, default=6, help="GPIB address of the 2955 (default: %(default)s)")
    commands = parser.add_subparsers(dest="command", required=True)
    for name, action, text in (("backup", backup, "read the EEPROM into a new file"),
                               ("diff", diff, "compare the EEPROM with a file"),
                               ("restore", restore, "write a file back to the EEPROM")):
        command = commands.add_parser(name, help=text)
        command.add_argument("file", metavar="FILE")
        command.set_defaults(action=action)
    command.add_argument("--calibration-only", action="store_true",
                         help="leave the settings slots and parameters as they are")
    command.add_argument("--save", metavar="FILE",
                         help="where to save the present contents (default: eeprom_before_restore_<time>.bin)")
    args = parser.parse_args()

    instrument = None
    try:
        if args.command == "backup" and os.path.exists(args.file):
            raise Failure(f"{args.file} exists already")
        instrument = Instrument(args.port, args.address)
        return args.action(instrument, args)
    except Failure as failure:
        print(f"\nError: {failure}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        print("\nInterrupted", file=sys.stderr)
        return 2
    finally:
        if instrument:
            instrument.close()


if __name__ == "__main__":
    sys.exit(main())
