import { describe, test } from 'node:test';
import assert from 'node:assert/strict';
import { Instrument, startBootLoader, EEPROM, NOVRAM } from '../instrument.js';
import { FakePort, fakeInstrument } from './fakes.mjs';

const memory = (address) => (address * 13 + (address >> 8)) & 0xFF;
const wanted = ({ start, size }) => Uint8Array.from({ length: size }, (_, i) => memory(start + i));

/* Most of the time is waiting, so all at once. */
describe('the instrument behind a serial port', { concurrency: true }, () => {
    test('a backup over USB finds the address and only reads', async () => {
        const port = fakeInstrument(memory, { address: 9 });
        const instrument = new Instrument(port);
        await instrument.open();
        assert.equal(instrument.isBoard, true);
        await instrument.setUp(6); /* not asked for: the board tells */
        assert.ok(port.lines.includes('++addr 9'));
        await instrument.show('BACKUP IN PROGRESS');
        assert.deepEqual(await instrument.backUp(NOVRAM), wanted(NOVRAM));
        assert.deepEqual(await instrument.backUp(EEPROM), wanted(EEPROM));
        await instrument.close();
        assert.equal(port.dtr, false, 'the GPIB socket is free again');
        assert.equal(port.readable, null, 'the port is closed');
        assert.equal(port.lines.filter((line) => /DU|PO|SE|SD/.test(line)).length, 0, 'nothing is written');
        assert.ok(port.lines.every((line) => line.length <= 125), 'no line is too long for the original');
        assert.ok(port.lines.includes('ESRS'), 'the screen comes back');
    });

    test('a backup through an AR488 uses the address given', async () => {
        const port = fakeInstrument(memory, { version: 'AR488 GPIB controller', address: 6 });
        const instrument = new Instrument(port);
        await instrument.open();
        assert.equal(instrument.isBoard, false);
        await instrument.setUp(6);
        assert.ok(port.lines.includes('++addr 6'));
        assert.deepEqual(await instrument.backUp(NOVRAM), wanted(NOVRAM));
        await instrument.close();
    });

    test('readings that differ, and empty memories, are not saved', async () => {
        let count = 0;
        for (const [content, message] of [[() => count++ & 0xFF, /differ/], [() => 255, /reads the same/]]) {
            const instrument = new Instrument(fakeInstrument(content));
            await instrument.open();
            await instrument.setUp(6);
            await assert.rejects(instrument.backUp(NOVRAM), message);
            await instrument.close();
        }
    });

    test('our firmware changes to the boot loader at 1200 baud', async () => {
        const port = fakeInstrument(memory);
        await startBootLoader(port);
        assert.deepEqual(port.opens, [115200, 1200]);
    });

    test('a board on the desk, which only waits for the instrument, changes too', async () => {
        const port = new FakePort(() => {});
        port.whenOpen = () => {
            clearInterval(port.timer);
            port.timer = setInterval(() => port.send("# waiting for the instrument's reset line\r\n"), 200);
            port.timer.unref();
        };
        await startBootLoader(port);
        assert.deepEqual(port.opens, [115200, 1200]);
    });

    test('another device is left alone', async () => {
        const other = fakeInstrument(memory, { version: 'AR488 GPIB controller' });
        await assert.rejects(startBootLoader(other), /another device/);
        const silent = new FakePort(() => {});
        await assert.rejects(startBootLoader(silent), /Nothing answers/);
        assert.deepEqual([other.opens, silent.opens], [[115200], [115200]]);
    });
});
