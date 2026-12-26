import test from 'node:test';
import assert from 'node:assert/strict';
import { BootLoader } from '../picoboot.js';
import { FLASH_START, FIRMWARE_END } from '../uf2.js';
import { FakeBootLoader } from './fakes.mjs';

const image = (size) => Uint8Array.from({ length: size }, (_, i) => (i * 31 + (i >> 8)) & 0xFF);

async function connected(options) {
    const device = new FakeBootLoader(options);
    const loader = new BootLoader(device);
    await loader.open();
    return { device, loader };
}

test('a firmware is written over an old one, read back, and started', async () => {
    const { device, loader } = await connected({ content: new Uint8Array(300000).fill(0x55) });
    const table = image(4096);
    device.flash.set(table, FIRMWARE_END - FLASH_START);
    const data = image(200 * 1024 + 256); /* ends inside a sector */
    const parts = [];
    await loader.write(FLASH_START, data, (part) => parts.push(part));
    assert.deepEqual(await loader.read(FLASH_START, data.length), data);
    assert.equal(parts.at(-1), 1);
    assert.equal(device.erased.size, Math.ceil(data.length / 4096), 'only the sectors of the firmware are erased');
    assert.deepEqual(device.flash.slice(FIRMWARE_END - FLASH_START), table, 'the frequency response table stays');
    await loader.restart();
    assert.deepEqual(device.rebooted, { flags: 0, delay: 500 });
    assert.equal(device.opened, false);
});

test('the USB drive is locked out first', async () => {
    const { device } = await connected();
    assert.deepEqual(device.log, [0x01, 0x06]);
});

test('only the big package of the chip is a PicoCPU', async () => {
    assert.equal(await (await connected()).loader.isRp2350B(), true);
    assert.equal(await (await connected({ gpios: 30 })).loader.isRp2350B(), false);
});

test('a refused command gives the reason, and the next one works', async () => {
    const { loader } = await connected();
    await assert.rejects(loader.write(0x10000000 + 2 * 1024 * 1024, image(256)), /flash erase: invalid address/);
    assert.equal((await loader.read(FLASH_START, 256)).length, 256);
});

test('an unplugged board ends the update with an error', async () => {
    const { device, loader } = await connected();
    device.unplugAt = 64 * 1024;
    await assert.rejects(loader.write(FLASH_START, image(200 * 1024)), /disconnected/);
});
