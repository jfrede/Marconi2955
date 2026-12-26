/* Reads a .uf2 file of the firmware into one block of flash contents. */

export const FLASH_START = 0x10000000;
/* The last 4 KB sector holds the frequency response table of the instrument (docs/data-formats.md). */
export const FIRMWARE_END = 0x101FF000;

const BLOCK_SIZE = 512;
const MAGIC_START_0 = 0x0A324655, MAGIC_START_1 = 0x9E5D5157, MAGIC_END = 0x0AB16F30;
const FLAG_NOT_MAIN_FLASH = 0x1, FLAG_FAMILY = 0x2000;
const FAMILY_RP2350_ARM = 0xE48BFF59;
const FAMILY_ABSOLUTE = 0xE48BFF57; /* the SDK's dummy block for erratum RP2350-E10, not needed over PICOBOOT */
const PAYLOAD = 256;

/* Returns { address, data }, or throws if the file is not a complete firmware for the board. */
export function parseUf2(bytes) {
    if (!bytes.length || bytes.length % BLOCK_SIZE)
        throw new Error('The firmware file is cut short or is not a .uf2 file.');
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const blocks = [];
    for (let at = 0; at < bytes.length; at += BLOCK_SIZE) {
        const word = (offset) => view.getUint32(at + offset, true);
        if (word(0) !== MAGIC_START_0 || word(4) !== MAGIC_START_1 || word(508) !== MAGIC_END)
            throw new Error('The firmware file is damaged or is not a .uf2 file.');
        const flags = word(8), family = word(28);
        if ((flags & FLAG_NOT_MAIN_FLASH) || ((flags & FLAG_FAMILY) && family === FAMILY_ABSOLUTE))
            continue;
        if (!(flags & FLAG_FAMILY) || family !== FAMILY_RP2350_ARM)
            throw new Error('The firmware file is for another processor.');
        blocks.push({ address: word(12), size: word(16), number: word(20), total: word(24), at: at + 32 });
    }
    if (!blocks.length)
        throw new Error('The firmware file holds no program.');
    const data = new Uint8Array(blocks.length * PAYLOAD);
    blocks.forEach((block, i) => {
        if (block.size !== PAYLOAD || block.number !== i || block.total !== blocks.length
            || block.address !== FLASH_START + i * PAYLOAD)
            throw new Error('The firmware file has a gap or an unknown layout.');
        data.set(bytes.subarray(block.at, block.at + PAYLOAD), i * PAYLOAD);
    });
    if (FLASH_START + data.length > FIRMWARE_END)
        throw new Error('The firmware is too big: it would overwrite the frequency response table.');
    return { address: FLASH_START, data };
}

/* The version that the HELP page of a firmware shows, or null if this is not our firmware. */
export function findVersion(flash) {
    const text = new TextDecoder('latin1').decode(flash);
    const match = /VERSION (\d+\.\d+(?:\.\d+)?\+?)\0/.exec(text);
    return match && match[1];
}
