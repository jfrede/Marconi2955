# The front panel as a container

This folder runs the browser front panel of the new firmware on a server. Use it to let a
few people try the firmware without an instrument. Every visitor gets an instrument of their
own. The image contains only this project's code, with no original ROM and no EEPROM data.

## What runs

- One static program (`fw/host/panel.c`) and its page in an otherwise empty image, with no
  shell. It runs as user `nobody` with a read-only file system, no capabilities and
  `no-new-privileges`. Processes, memory and CPU are limited.
- The main process serves the page. Each browser gets its own child process with one
  emulated instrument, which it finds again through a cookie (`m2955`, a random id). The
  child plays the supply: every switch-on with the panel's `SUPPLY ON` switch runs the
  instrument in a new process, so an instrument takes two processes.
- `--sessions` sets how many instruments run at most (default here 8). When all are in use,
  the page says so and keeps trying.
- `--idle` sets after how many seconds without a request an instrument is ended
  (default here 600). The page stops polling while its tab is hidden, so a forgotten tab
  frees its instrument too. If the visitor comes back later, a new instrument starts.
  Requests that a hung instrument no longer takes do not count, so it is ended the same way.
  An ending instrument gets two seconds to save its state; then all its processes are killed.
- An instrument that no page is watching stops emulating and uses no CPU. A watched one
  needs about 0.5 % of one CPU core and 1–2 MB of memory.
- The EEPROM starts with the calibration data of ideal analog parts, so readings match the
  applied signals.
- EEPROM and NOVRAM are kept in the volume `state` (`--state /state`) and shared by all
  visitors: STORE slots, parameters and the settings at power-off. An instrument starts with
  what was saved last, by whichever visitor. A visitor who changes the calibration data in the
  service menu changes it for everyone.

## Start it

On the server, from this folder:

```
docker compose up -d --build
```

The container listens only on `127.0.0.1:2955` of the host. It cannot be reached from the
network, only through Caddy. Do not change this to `2955:2955`: Docker opens published ports
past most host firewalls.

To change the limits, edit `command:` in `compose.yaml`. Keep `pids_limit` above
`--sessions` + 2.

Logs (one line for each instrument started or stopped):

```
docker compose logs -f
```

After pulling a new version of the repository, run `docker compose up -d --build` again. To show
the version on the HELP page, put this in front of the command:
`FIRMWARE_VERSION="1.0.$(git rev-list --count HEAD)-$(git rev-parse --short=7 HEAD)"`.
The volume stays. To start again from the ideal EEPROM, remove it along with the container:

```
docker compose down -v
```

## Caddy in front

Caddy provides HTTPS and asks for a password. Without a password, anyone who finds the
address can take all the instruments. Make a password hash:

```
caddy hash-password
```

Then add a site like the one in [Caddyfile.example](Caddyfile.example) to your Caddyfile,
with your host name, a user name and the hash, and reload Caddy. Give the user name and
password to your testers.

If Caddy itself runs in Docker, remove `ports:` from `compose.yaml`. Put both containers in
one Docker network instead, and use `reverse_proxy panel:2955` in the Caddyfile.

## What visitors can do

They can do everything the front panel offers: keys and the VARIABLE knob. Below the panel
they can apply an RF signal (frequency, power, N or BNC socket), an AF signal (level,
frequency, SINAD), and the over-temperature alarm of the N socket pad. Modulation of the RF
signal, the AF filters and the scope trace are not simulated (see
[docs/architecture.md](../docs/architecture.md)). The character shapes are this project's own.

## Without Docker

```
make -C fw panel
mkdir -p state
fw/build/panel --listen 127.0.0.1 --port 2955 --sessions 8 --idle 600 --state state
```

Leave out `--state` to lose what the instruments store when they end.
