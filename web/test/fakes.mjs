/* Stand-ins for the hardware: the RP2350's boot loader over WebUSB, and a serial port with the instrument. */

const FLASH_START = 0x10000000, SECTOR = 4096;

export function makeUf2(data, { family = 0xE48BFF59 } = {}) {
    const total = data.length / 256;
    const file = new Uint8Array((total + 1) * 512);
    const view = new DataView(file.buffer);
    const block = (index, address, payload, number, count, blockFamily) => {
        const at = index * 512;
        [0x0A324655, 0x9E5D5157, 0x2000, address, 256, number, count, blockFamily]
            .forEach((word, i) => view.setUint32(at + 4 * i, word, true));
        file.set(payload, at + 32);
        view.setUint32(at + 508, 0x0AB16F30, true);
    };
    block(0, 0x10FFFF00, new Uint8Array(256).fill(0xEF), 0, 2, 0xE48BFF57); /* as the SDK puts it there */
    for (let i = 0; i < total; i++)
        block(i + 1, FLASH_START + i * 256, data.subarray(i * 256, (i + 1) * 256), i, total, family);
    return file;
}

/*
 * Written from boot/picoboot.h of the SDK and from picotool, not from picoboot.js. Like NOR flash, a write only clears
 * bits, so a missing erase shows.
 */
export class FakeBootLoader {
    constructor({ gpios = 48, size = 2 * 1024 * 1024, content } = {}) {
        this.flash = new Uint8Array(size).fill(0xFF);
        if (content)
            this.flash.set(content);
        this.gpios = gpios;
        this.opened = false;
        this.erased = new Set();
        this.log = [];
        const endpoints = (a, b) => [{ endpointNumber: a, direction: 'in' }, { endpointNumber: b, direction: 'out' }];
        this.configuration = {
            interfaces: [
                { interfaceNumber: 0, alternate: { interfaceClass: 0x08, endpoints: endpoints(1, 2) } },
                { interfaceNumber: 1, alternate: { interfaceClass: 0xFF, endpoints: endpoints(4, 3) } },
            ],
        };
        this.phase = 'command';
        this.status = 0;
    }

    async open() { this.opened = true; }
    async close() { this.opened = false; }
    async selectConfiguration() {}
    async claimInterface(number) {
        if (number !== 1)
            throw new Error('protected class');
    }
    async clearHalt() { this.halted = false; }

    async controlTransferOut({ request, index }) {
        if (request !== 0x41 || index !== 1)
            throw new Error('bad control request');
        this.phase = 'command';
        this.halted = false;
        return { status: 'ok' };
    }

    async controlTransferIn() {
        const data = new DataView(new ArrayBuffer(16));
        data.setUint32(4, this.status, true);
        return { status: 'ok', data };
    }

    stall(status) {
        this.status = status;
        this.halted = true;
        return { status: 'stall' };
    }

    async transferOut(endpoint, bytes) {
        if (endpoint !== 3)
            throw new Error('wrong endpoint');
        if (this.halted)
            return { status: 'stall' };
        const data = new Uint8Array(bytes.buffer ?? bytes, bytes.byteOffset ?? 0, bytes.byteLength).slice();
        if (this.phase === 'data out') {
            this.phase = 'ack in';
            return this.write(data);
        }
        if (this.phase === 'ack out') {
            this.phase = 'command';
            return { status: 'ok' };
        }
        if (this.phase !== 'command' || data.length !== 32)
            throw new Error(`a packet of ${data.length} bytes in phase ${this.phase}`);
        const view = new DataView(data.buffer);
        if (view.getUint32(0, true) !== 0x431FD10B)
            throw new Error('bad magic');
        const id = data[8];
        this.command = { id, size: data[9], length: view.getUint32(12, true), a: view.getUint32(16, true), b: view.getUint32(20, true),
            args: data.slice(16) };
        this.log.push(id);
        const sizes = { 0x01: 1, 0x03: 8, 0x05: 8, 0x06: 0, 0x0A: 16, 0x84: 8, 0x8C: 5 };
        if (!(id in sizes))
            return this.stall(1);
        if (data[9] !== sizes[id])
            return this.stall(2);
        this.phase = id & 0x80 ? 'data in' : this.command.length ? 'data out' : 'ack in';
        const { a, b, length } = this.command;
        const at = a - FLASH_START;
        if (id === 0x03) {
            if (a % SECTOR || b % SECTOR)
                return this.stall(5);
            if (at < 0 || at + b > this.flash.length)
                return this.stall(4);
            this.flash.fill(0xFF, at, at + b);
            for (let s = at; s < at + b; s += SECTOR)
                this.erased.add(s);
        } else if (id === 0x05 && (a % 256 || b !== length)) {
            return this.stall(b !== length ? 3 : 5);
        } else if (id === 0x0A) {
            this.rebooted = { flags: a, delay: b };
        }
        return { status: 'ok' };
    }

    write(data) {
        const at = this.command.a - FLASH_START;
        if (data.length !== this.command.length)
            return this.stall(3);
        if (this.unplugAt !== undefined && at >= this.unplugAt)
            throw new Error('The device was disconnected.');
        data.forEach((byte, i) => { this.flash[at + i] &= byte; });
        return { status: 'ok' };
    }

    async transferIn(endpoint, length) {
        if (endpoint !== 4)
            throw new Error('wrong endpoint');
        if (this.halted)
            return { status: 'stall' };
        if (this.phase === 'ack in') {
            this.phase = 'command';
            return { status: 'ok', data: new DataView(new ArrayBuffer(0)) };
        }
        if (this.phase !== 'data in' || length !== this.command.length)
            throw new Error(`a read of ${length} bytes in phase ${this.phase}`);
        this.phase = 'ack out';
        const { id, a, args } = this.command;
        const bytes = id === 0x8C ? new Uint8Array(args[0] === 0x18 && args[4] ? [this.gpios, 0] : [0, 0])
            : this.flash.slice(a - FLASH_START, a - FLASH_START + length);
        return { status: 'ok', data: new DataView(bytes.buffer) };
    }
}

/* A serial port. answer(line, send) gets each line that the page sends. */
export class FakePort {
    constructor(answer) {
        this.answer = answer;
        this.opens = [];
        this.lines = [];
    }

    async open({ baudRate }) {
        if (this.readable)
            throw new Error('already open');
        this.opens.push(baudRate);
        let buffer = '';
        this.readable = new ReadableStream({ start: (controller) => { this.controller = controller; } });
        this.writable = new WritableStream({
            write: (bytes) => {
                buffer += new TextDecoder().decode(bytes);
                for (let end; (end = buffer.indexOf('\r')) >= 0; buffer = buffer.slice(end + 1)) {
                    this.lines.push(buffer.slice(0, end));
                    this.answer(buffer.slice(0, end), (text) => this.send(text));
                }
            },
        });
        this.whenOpen?.();
    }

    send(text) {
        try {
            this.controller.enqueue(new TextEncoder().encode(text));
        } catch { /* closed meanwhile */ }
    }

    async setSignals(signals) { this.dtr = signals.dataTerminalReady; }

    async close() {
        if (this.readable.locked || this.writable.locked)
            throw new Error('the streams are still in use');
        this.readable = this.writable = null;
    }
}

/* An instrument with this memory, a Map from address to byte, behind our board (own address) or an AR488. */
export function fakeInstrument(memory, { version = 'Marconi 2955 serial GPIB, AR488 compatible, ver. 1', address = 6 } = {}) {
    let answers = [], selected = 1, notReady = 0;
    return new FakePort((line, send) => {
        if (line === '++ver')
            send(`${version}\r\n`);
        else if (line.startsWith('++addr '))
            selected = Number(line.slice(7));
        else if (line.startsWith('++spoll '))
            Number(line.slice(8)) === address && send('0\r\n');
        else if (line === '++read eoi')
            selected === address && send(notReady-- > 0 ? '\n' : `${answers.shift() ?? ''}\r\n`);
        else if (!line.startsWith('++') && selected === address) {
            answers = [...line.matchAll(/PE(\d+)/g)].map(([, at]) => String(memory(Number(at))));
            notReady = 1;
        }
    });
}
