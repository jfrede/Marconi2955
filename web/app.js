/* The page: what the buttons do. */
import { BootLoader, BOOT_LOADER_FILTER } from './picoboot.js';
import { Instrument, startBootLoader, BOARD_PORT_FILTER, EEPROM, NOVRAM } from './instrument.js';
import { parseUf2, findVersion, FLASH_START } from './uf2.js';

const RELEASES = 'firmware.json'; /* made by tools/build_update_site.py */
const SCAN_STEP = 128 * 1024, SCAN_SIZE = 512 * 1024; /* where to look for the version of the installed firmware */

const $ = (id) => document.getElementById(id);
const buttons = ['backup', 'boot-loader', 'connect', 'install'].map($);
let releases = [];
let board = null; /* the connected boot loader */
let busy = false;

function refresh() {
    const { usb, serial } = navigator;
    for (const button of buttons)
        button.disabled = busy;
    $('backup').disabled ||= !serial;
    $('boot-loader').disabled ||= !serial;
    $('connect').disabled ||= !usb;
    $('install').disabled ||= !board || !chosen();
}

function say(id, text, kind = '') {
    $(id).textContent = text;
    $(id).className = kind;
}

function showProgress(id, part) {
    $(id).hidden = part === null;
    $(id).value = part ?? 0;
}

/* Runs what a button does, one at a time, and shows what went wrong. */
function onClick(id, statusId, action) {
    $(id).addEventListener('click', async () => {
        busy = true;
        refresh();
        say(statusId, '');
        try {
            await action();
        } catch (error) {
            if (error.name === 'NotFoundError' && /No (port|device) selected/i.test(error.message))
                say(statusId, 'No device was chosen.');
            else
                say(statusId, error.name === 'SecurityError' || error.name === 'NetworkError' || error.name === 'InvalidStateError'
                    ? `The device could not be opened: ${error.message} Is another program using it? On Linux, see Help below.`
                    : error.message, 'bad');
        } finally {
            busy = false;
            refresh();
        }
    });
}

/* ---- backup ---------------------------------------------------------------------------- */

const overUsb = () => document.querySelector('input[name="link"]:checked').value === 'board';

function offerFile(name, bytes, text) {
    const link = document.createElement('a');
    link.href = URL.createObjectURL(new Blob([bytes], { type: 'application/octet-stream' }));
    link.download = name;
    link.textContent = text;
    link.className = 'file';
    $('backup-files').append(link);
}

async function backUp() {
    const address = Number($('address').value);
    if (!overUsb() && !(Number.isInteger(address) && address >= 0 && address <= 30 && $('address').value !== ''))
        throw new Error('A GPIB address is a number from 0 to 30.');
    const port = await navigator.serial.requestPort({ filters: overUsb() ? [BOARD_PORT_FILTER] : [] });
    for (const link of $('backup-files').children)
        URL.revokeObjectURL(link.href);
    $('backup-files').replaceChildren();

    const instrument = new Instrument(port);
    say('backup-status', 'Connecting…');
    await instrument.open();
    try {
        await instrument.setUp(address);
        const share = NOVRAM.size / (NOVRAM.size + EEPROM.size);
        say('backup-status', 'Reading, everything twice. Please leave the instrument alone meanwhile.');
        /* The NOVRAM first: it follows the settings, which the message on the screen does not change. */
        const novram = await instrument.backUp(NOVRAM, (part) => showProgress('backup-progress', part * share));
        await instrument.show('BACKUP IN PROGRESS');
        const eeprom = await instrument.backUp(EEPROM, (part) => showProgress('backup-progress', share + part * (1 - share)));
        const now = new Date();
        const stamp = new Date(now - now.getTimezoneOffset() * 60000).toISOString().slice(0, 16).replace(/[-:]/g, '').replace('T', '_');
        offerFile(`marconi2955_eeprom_${stamp}.bin`, eeprom, 'Save the EEPROM file');
        offerFile(`marconi2955_novram_${stamp}.bin`, novram, 'Save the NOVRAM file');
        say('backup-status', 'Read and compared. Save both files and keep a copy in a safe place:', 'good');
    } finally {
        showProgress('backup-progress', null);
        await instrument.close();
    }
}

/* ---- firmware -------------------------------------------------------------------------- */

const chosen = () => releases.find((release) => release.version === $('version').value)
    ?.images.find((image) => image.model === $('model').value);

function setBoard(value) {
    board = value;
    refresh();
}

async function changeToBootLoader() {
    const port = await navigator.serial.requestPort({ filters: [BOARD_PORT_FILTER] });
    say('boot-status', 'Asking the firmware…');
    await startBootLoader(port);
    say('boot-status', 'The board changes to its boot loader. Go on with the next step.', 'good');
}

/* The version in the flash, or null. */
async function installedVersion(loader) {
    const flash = new Uint8Array(SCAN_SIZE);
    for (let at = 0; at < SCAN_SIZE; at += SCAN_STEP) {
        flash.set(await loader.read(FLASH_START + at, SCAN_STEP), at);
        const version = findVersion(flash.subarray(0, at + SCAN_STEP));
        if (version)
            return version;
    }
    return null;
}

async function connect() {
    const device = await navigator.usb.requestDevice({ filters: [BOOT_LOADER_FILTER] });
    if (board)
        await board.close();
    setBoard(null);
    say('connect-status', 'Connecting…');
    const loader = new BootLoader(device);
    try {
        await loader.open();
        if (!await loader.isRp2350B())
            throw new Error('This is another board with an RP2350, not a PicoCPU.');
        const version = await installedVersion(loader);
        say('connect-status', version ? `Connected. Version ${version} is installed.`
            : 'Connected. No version of this firmware was found on the board.', 'good');
        setBoard(loader);
    } catch (error) {
        await loader.close().catch(() => {});
        throw error;
    }
}

async function fetchImage(image) {
    const response = await fetch(image.file);
    if (!response.ok)
        throw new Error(`The firmware could not be loaded (${response.status}).`);
    const bytes = new Uint8Array(await response.arrayBuffer());
    const hash = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
    if (Array.from(hash, (byte) => byte.toString(16).padStart(2, '0')).join('') !== image.sha256)
        throw new Error('The firmware file arrived damaged. Please try again.');
    return parseUf2(bytes);
}

async function install() {
    const version = $('version').value;
    const loader = board;
    const progress = (from, to) => (part) => showProgress('install-progress', from + part * (to - from));
    try {
        say('install-status', 'Loading the firmware…');
        const { address, data } = await fetchImage(chosen());
        say('install-status', 'Writing. Please leave the cable plugged in.');
        await loader.write(address, data, progress(0, 0.8));
        say('install-status', 'Checking…');
        const present = await loader.read(address, data.length, progress(0.8, 1));
        if (present.some((byte, i) => byte !== data[i]))
            throw new Error('The board does not hold what was written. Please install once more.');
        await loader.restart();
        setBoard(null);
        say('connect-status', '');
        say('boot-status', '');
        say('install-status', `Version ${version} is installed and checked, and the board has restarted. `
            + 'In the instrument, the HELP page shows the version.', 'good');
    } finally {
        showProgress('install-progress', null);
    }
}

/* ---- the choice of version ------------------------------------------------------------- */

function fill(select, values, label) {
    const before = select.value;
    select.replaceChildren(...values.map((value) => new Option(label(value), value)));
    if (values.includes(before))
        select.value = before;
}

function showChoice() {
    const model = $('model').value;
    const fitting = releases.filter((release) => release.images.some((image) => image.model === model));
    fill($('version'), fitting.map((release) => release.version), (version) => {
        const release = releases.find((r) => r.version === version);
        return `${version} (${release.date}${release.prerelease ? ', test version' : ''})`;
    });
    const release = releases.find((r) => r.version === $('version').value);
    /* GitHub made this HTML from the project's own release notes and cleaned it. */
    $('notes').innerHTML = release?.notes_html ?? '';
    $('notes-box').hidden = !release?.notes_html;
    const image = chosen();
    if (image)
        $('download').href = image.file;
    refresh();
}

async function loadReleases() {
    try {
        const response = await fetch(RELEASES, { cache: 'no-cache' });
        if (!response.ok)
            throw new Error(String(response.status));
        ({ releases } = await response.json());
    } catch (error) {
        say('install-status', `The list of versions could not be loaded (${error.message}).`, 'bad');
        return;
    }
    if (!releases.length)
        say('install-status', 'No version has been released yet.');
    const models = [...new Set(releases.flatMap((release) => release.images.map((image) => image.model)))].sort();
    fill($('model'), models, (model) => `Marconi ${model}`);
    /* The newest version that is not a test version comes first. */
    releases.sort((a, b) => a.prerelease - b.prerelease);
    showChoice();
}

$('unsupported').hidden = Boolean(navigator.usb && navigator.serial);
for (const radio of document.querySelectorAll('input[name="link"]'))
    radio.addEventListener('change', () => { $('address-row').hidden = overUsb(); });
$('model').addEventListener('change', showChoice);
$('version').addEventListener('change', showChoice);
onClick('backup', 'backup-status', backUp);
onClick('boot-loader', 'boot-status', changeToBootLoader);
onClick('connect', 'connect-status', connect);
onClick('install', 'install-status', install);
navigator.usb?.addEventListener('disconnect', ({ device }) => {
    if (board?.device === device) {
        setBoard(null);
        say('connect-status', 'The board was unplugged.');
    }
});
/* Leaving the page in the middle of a write would leave half a firmware. */
window.addEventListener('beforeunload', (event) => { if (busy) event.preventDefault(); });
refresh();
await loadReleases();
