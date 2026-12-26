/*
 * The USB boot loader in the ROM of the RP2350, over its PICOBOOT interface, as picotool uses it.
 * The commands and their layout are in the Pico SDK, boot/picoboot.h.
 */
import { FLASH_START } from './uf2.js';

export const BOOT_LOADER_FILTER = { vendorId: 0x2E8A, productId: 0x000F };

const MAGIC = 0x431FD10B;
const CMD = {
    EXCLUSIVE_ACCESS: 0x01, FLASH_ERASE: 0x03, WRITE: 0x05, EXIT_XIP: 0x06, REBOOT2: 0x0A, READ: 0x84, OTP_READ: 0x8C,
};
const IF_RESET = 0x41, IF_CMD_STATUS = 0x42;
const STATUS_NAMES = ['ok', 'unknown command', 'invalid command length', 'invalid transfer length', 'invalid address',
    'bad alignment', 'interleaved write', 'rebooting', 'unknown error', 'invalid state', 'not permitted',
    'invalid argument', 'buffer too small', 'precondition not met', 'modified data', 'invalid data', 'not found',
    'unsupported modification'];
const DEVICE_TO_HOST = 0x80; /* bit in the command number */
const SECTOR = 4096;
const CHUNK = 8 * SECTOR; /* small enough for a smooth progress bar */
const OTP_NUM_GPIOS = 0x18; /* the package number of GET_INFO is wrong on the A2 chips, so ask here */
const RP2350B_GPIOS = 48;
const REBOOT_DELAY_MS = 500;

const u32 = (...values) => new Uint8Array(new Uint32Array(values).buffer);

export class BootLoader {
    constructor(device) {
        this.device = device;
        this.token = 1;
    }

    async open() {
        const { device } = this;
        await device.open();
        if (!device.configuration)
            await device.selectConfiguration(1);
        /* Interface 0 is the USB drive; PICOBOOT is the vendor specific one. */
        const pico = device.configuration.interfaces.find((i) => i.alternate.interfaceClass === 0xFF);
        if (!pico)
            throw new Error('This device has no PICOBOOT interface.');
        this.interface = pico.interfaceNumber;
        for (const endpoint of pico.alternate.endpoints)
            this[endpoint.direction] = endpoint.endpointNumber;
        await device.claimInterface(this.interface);
        await this.reset();
        await this.command(CMD.EXCLUSIVE_ACCESS, new Uint8Array([1])); /* no writes through the USB drive meanwhile */
        await this.command(CMD.EXIT_XIP);
    }

    async close() {
        if (this.device.opened)
            await this.device.close();
    }

    async reset() {
        await this.device.clearHalt('in', this.in);
        await this.device.clearHalt('out', this.out);
        await this.device.controlTransferOut(
            { requestType: 'vendor', recipient: 'interface', request: IF_RESET, value: 0, index: this.interface });
    }

    /* Why the boot loader refused the last command. */
    async failure(name) {
        const { data } = await this.device.controlTransferIn(
            { requestType: 'vendor', recipient: 'interface', request: IF_CMD_STATUS, value: 0, index: this.interface }, 16);
        const code = data.getUint32(4, true);
        await this.reset();
        return new Error(`The boot loader refused to ${name}: ${STATUS_NAMES[code] ?? `error ${code}`}.`);
    }

    /* Sends one command. transfer is the data to send, or the number of bytes to fetch. */
    async command(id, args = new Uint8Array(0), transfer = 0) {
        const { device } = this;
        const name = Object.keys(CMD).find((key) => CMD[key] === id).toLowerCase().replaceAll('_', ' ');
        const fetching = (id & DEVICE_TO_HOST) !== 0;
        const length = fetching ? transfer : transfer.length ?? 0;
        const packet = new Uint8Array(32);
        packet.set(u32(MAGIC, this.token++), 0);
        packet[8] = id;
        packet[9] = args.length;
        packet.set(u32(length), 12);
        packet.set(args, 16);

        const checked = async (promise) => {
            const result = await promise;
            if (result.status !== 'ok')
                throw await this.failure(name);
            return result;
        };
        await checked(device.transferOut(this.out, packet));
        let data;
        if (fetching) {
            const result = await checked(device.transferIn(this.in, length));
            if (result.data.byteLength !== length)
                throw new Error(`The boot loader sent ${result.data.byteLength} bytes instead of ${length}.`);
            data = new Uint8Array(result.data.buffer, result.data.byteOffset, length);
            await checked(device.transferOut(this.out, new Uint8Array(1))); /* the acknowledge, as picotool sends it */
        } else {
            if (length)
                await checked(device.transferOut(this.out, transfer));
            await checked(device.transferIn(this.in, 64));
        }
        return data;
    }

    /* The PicoCPU has the big package of the chip. Another Pico in its boot loader mostly has the small one. */
    async isRp2350B() {
        const args = new Uint8Array([OTP_NUM_GPIOS, 0, 1, 0, 1]); /* row, number of rows, with ECC */
        const data = await this.command(CMD.OTP_READ, args, 2);
        return (data[0] | (data[1] << 8)) === RP2350B_GPIOS;
    }

    /* Any part of the flash. progress gets 0 to 1. */
    async read(address, length, progress = () => {}) {
        const image = new Uint8Array(length);
        for (let at = 0; at < length; at += CHUNK) {
            const size = Math.min(CHUNK, length - at);
            image.set(await this.command(CMD.READ, u32(address + at, size), size), at);
            progress((at + size) / length);
        }
        return image;
    }

    /* Erases only the sectors that data covers, and writes them. */
    async write(address, data, progress = () => {}) {
        if (address < FLASH_START || address % SECTOR)
            throw new Error('A firmware must start at a flash sector.');
        const padded = new Uint8Array(Math.ceil(data.length / SECTOR) * SECTOR).fill(0xFF);
        padded.set(data);
        for (let at = 0; at < padded.length; at += CHUNK) {
            const chunk = padded.slice(at, at + CHUNK);
            const range = u32(address + at, chunk.length);
            await this.command(CMD.FLASH_ERASE, range);
            await this.command(CMD.WRITE, range, chunk);
            progress((at + chunk.length) / padded.length);
        }
    }

    /* Starts the program in the flash, as after switching on. */
    async restart() {
        await this.command(CMD.REBOOT2, u32(0, REBOOT_DELAY_MS, 0, 0));
        await this.close();
    }
}
