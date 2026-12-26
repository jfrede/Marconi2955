// node --test web/test/*.test.mjs
import test from 'node:test';
import assert from 'node:assert/strict';
import { parseUf2, findVersion, FLASH_START, FIRMWARE_END } from '../uf2.js';
import { makeUf2 } from './fakes.mjs';

const image = (size) => Uint8Array.from({ length: size }, (_, i) => (i * 7) & 0xFF);

test('a firmware file gives its flash contents, without the dummy block', () => {
    const data = image(1024);
    const parsed = parseUf2(makeUf2(data));
    assert.equal(parsed.address, FLASH_START);
    assert.deepEqual(parsed.data, data);
});

test('damaged and foreign files are refused', () => {
    const good = makeUf2(image(1024));
    assert.throws(() => parseUf2(new Uint8Array(0)), /cut short/);
    assert.throws(() => parseUf2(good.subarray(0, 700)), /cut short/);
    assert.throws(() => parseUf2(good.subarray(0, 512 * 3)), /gap/); /* the last blocks are missing */
    const broken = good.slice();
    broken[512] ^= 1;
    assert.throws(() => parseUf2(broken), /damaged/);
    assert.throws(() => parseUf2(makeUf2(image(1024), { family: 0xE48BFF56 })), /another processor/); /* RP2040 */
});

test('a firmware must leave the sector of the frequency response table alone', () => {
    const room = FIRMWARE_END - FLASH_START;
    assert.equal(parseUf2(makeUf2(new Uint8Array(room))).data.length, room);
    assert.throws(() => parseUf2(makeUf2(new Uint8Array(room + 256))), /too big/);
});

test('the version is found in the flash', () => {
    const flash = (text) => new Uint8Array([255, 0, ...new TextEncoder().encode(text), 0, 255]);
    assert.equal(findVersion(flash('VERSION 1.1.12')), '1.1.12');
    assert.equal(findVersion(flash('VERSION 1.0.3+')), '1.0.3+');
    assert.equal(findVersion(flash('VERSION x')), null);
    assert.equal(findVersion(new Uint8Array(4096).fill(255)), null);
});
