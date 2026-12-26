/*
 * The instrument behind a serial port: the PicoCPU's own USB port, which acts as an AR488 GPIB adapter,
 * or a real AR488 on the GPIB socket. The same way of reading as tools/eeprom_backup.py. See docs/gpib.md.
 */
export const BOARD_PORT_FILTER = { usbVendorId: 0x2E8A, usbProductId: 0x0009 };

export const EEPROM = { start: 0xF000, size: 0x800 };
export const NOVRAM = { start: 0xEC00, size: 0x40 };

const BOARD_NAME = 'Marconi 2955'; /* in the answer of our firmware to ++ver */
const WAITING = '# waiting for the instrument'; /* what a board without the instrument's supply sends, see board.c */
const BOOT_LOADER_BAUD = 1200;
const READS_PER_LINE = 12; /* the original's input buffer takes 126 characters with the LF */
const ATTEMPTS = 3;
const LAST_ADDRESS = 30;
const SCREEN_COLS = 40, MESSAGE_ROW = 15;

const sleep = (ms) => new Promise((done) => setTimeout(done, ms));

export class Instrument {
    constructor(port, tries = 5) {
        this.port = port;
        this.tries = tries;
        this.pending = '';
        this.messageShown = false;
    }

    async open() {
        await this.port.open({ baudRate: 115200 });
        await this.port.setSignals({ dataTerminalReady: true, requestToSend: true });
        this.reader = this.port.readable.getReader();
        this.writer = this.port.writable.getWriter();
        this.receiving = this.receive();
        try {
            await this.findAdapter();
        } catch (error) {
            await this.close();
            throw error;
        }
    }

    async receive() {
        const decoder = new TextDecoder('latin1');
        try {
            for (;;) {
                const { value, done } = await this.reader.read();
                if (done)
                    break;
                this.pending += decoder.decode(value);
                this.arrived?.();
            }
        } catch (error) {
            this.lost = error; /* unplugged */
        }
        this.arrived?.();
    }

    async close() {
        try {
            if (!this.lost) {
                if (this.messageShown)
                    await this.send('ESRS', 300); /* the normal screen again */
                if (this.version)
                    await this.send('++loc');
            }
            await this.reader.cancel();
            await this.receiving;
            this.reader.releaseLock();
            this.writer.releaseLock();
            /* Our firmware gives the GPIB socket free again when DTR drops. */
            await this.port.setSignals({ dataTerminalReady: false });
        } catch (error) {
            if (!this.lost)
                console.warn(error);
        }
        await this.port.close().catch(() => {});
    }

    async send(text, pause = 20) {
        if (this.lost)
            throw new Error('The USB connection was lost.');
        await this.writer.write(new TextEncoder().encode(`${text}\r`));
        await sleep(pause); /* an adapter has no handshake on the serial side */
    }

    async flush() {
        await sleep(50);
        this.pending = '';
    }

    /* One line without its end, or null if it does not arrive in time. Debug messages (DG1) are left out. */
    async readLine(timeout) {
        const end = performance.now() + timeout;
        for (;;) {
            const line = await this.nextLine(end);
            if (line === null || !line.startsWith('# '))
                return line;
            this.waiting ||= line.startsWith(WAITING);
        }
    }

    async nextLine(end) {
        while (!this.pending.includes('\n')) {
            const left = end - performance.now();
            if (left <= 0 || this.lost)
                return null;
            await new Promise((done) => {
                const timer = setTimeout(done, left);
                this.arrived = () => { clearTimeout(timer); done(); };
            });
            this.arrived = undefined;
        }
        const at = this.pending.indexOf('\n');
        const line = this.pending.slice(0, at);
        this.pending = this.pending.slice(at + 1);
        return line.trim();
    }

    async findAdapter() {
        /* Some adapters restart when the port is opened. */
        for (let attempt = 0; attempt < this.tries; attempt++) {
            await this.flush();
            await this.send('++ver');
            const version = await this.readLine(1200);
            if (version) {
                while (await this.readLine(300) !== null); /* the answers to the earlier tries may still follow */
                this.version = version;
                return;
            }
        }
        throw new Error(this.waiting ? 'The board waits for the instrument. Please switch the instrument on.'
            : 'Nothing answers on this port. Is it the right one, and is the instrument switched on?');
    }

    get isBoard() {
        return this.version.includes(BOARD_NAME);
    }

    /* address: of the instrument on the bus. Our own board is asked for it, as only it can answer. */
    async setUp(address) {
        for (const setting of ['++auto 0', '++eos 2', '++eoi 0', '++eot_enable 0'])
            await this.send(setting);
        await this.send(`++addr ${this.isBoard ? await this.findAddress() : address}`);
    }

    async findAddress() {
        for (let address = 0; address <= LAST_ADDRESS; address++) {
            await this.send(`++spoll ${address}`, 0);
            if (await this.readLine(100) !== null)
                return address;
        }
        throw new Error('The instrument does not answer. Is it switched on?');
    }

    /* Sends a command and returns its answer lines, fewer if some do not arrive. */
    async ask(command, answers) {
        await this.send(command, 50);
        const lines = [];
        let end = performance.now() + 3000;
        while (lines.length < answers && performance.now() < end) {
            await this.send('++read eoi', 0); /* the answer is the handshake */
            const line = await this.readLine(2000);
            if (line === null)
                break;
            if (line) { /* an empty line: the instrument has no answer ready yet */
                lines.push(line);
                end = performance.now() + 3000;
            }
        }
        return lines;
    }

    async peek(addresses) {
        const command = addresses.map((address) => `PE${address}`).join('');
        for (let attempt = 0; attempt < ATTEMPTS; attempt++) {
            const lines = await this.ask(command, addresses.length);
            if (lines.length === addresses.length && lines.every((line) => /^\d+$/.test(line) && Number(line) < 256))
                return lines.map(Number);
            await this.send('PG', 300); /* drop what is left of the answer */
            await this.flush();
        }
        throw new Error('The instrument does not answer. Is it switched on, and is the GPIB address right?');
    }

    /* Blanks the instrument's screen, except for this message. */
    async show(text) {
        this.messageShown = true;
        await this.send(`ESSPCSWR${Math.floor((SCREEN_COLS - text.length) / 2)},${MESSAGE_ROW},${text}`);
        await this.send('DS', 300);
    }

    async readMemory({ start, size }, progress) {
        const image = new Uint8Array(size);
        for (let at = 0; at < size; at += READS_PER_LINE) {
            const count = Math.min(READS_PER_LINE, size - at);
            image.set(await this.peek(Array.from({ length: count }, (_, i) => start + at + i)), at);
            progress((at + count) / size);
        }
        return image;
    }

    /* Reads twice and compares. Never writes. */
    async backUp(memory, progress = () => {}) {
        const first = await this.readMemory(memory, (part) => progress(part / 2));
        const second = await this.readMemory(memory, (part) => progress(0.5 + part / 2));
        if (first.some((byte, i) => byte !== second[i]))
            throw new Error('Two readings of the same memory differ, so nothing was saved. Please try again.');
        if (first.every((byte) => byte === first[0]))
            throw new Error('Every byte reads the same. This is no valid memory content, so nothing was saved.');
        return first;
    }
}

/* Asks the running firmware to change to the boot loader, by setting its port to 1200 baud. */
export async function startBootLoader(port) {
    /* Other USB devices may restart at 1200 baud too, so first make sure that this is our firmware. On the desk it
     * waits for the instrument and does not answer, but says so. */
    const instrument = new Instrument(port, 2);
    try {
        await instrument.open();
        await instrument.close();
    } catch (error) {
        if (!instrument.waiting)
            throw error;
    }
    if (!instrument.waiting && !instrument.isBoard)
        throw new Error('This port belongs to another device, not to the PicoCPU board.');
    await port.open({ baudRate: BOOT_LOADER_BAUD });
    await port.close().catch(() => {}); /* the board may be gone already */
}
