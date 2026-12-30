# NX2Phone Dev: the connection to the PC

There are two editions of the same source:

| | NX2Phone | NX2Phone Dev |
|---|---|---|
| File | `switch/NX2Phone/NX2Phone.nro` | `switch/NX2Phone-Dev/NX2Phone-Dev.nro` |
| Icon | green | orange |
| Connection to the PC | not in it | yes, while NX2Phone Dev runs |

## Using it

1. Start NX2Phone Dev on the console. There is nothing else to do there.
2. On the PC, in the same network: `tools/dev/nx2phone.py status`. Without arguments, `nx2phone.py` lists all commands.

For AI assistants the same tool is an MCP server (`nx2phone.py mcp`).

This works without touching the console: reading the log live, screenshots, tapping and swiping, buttons and keys,
turning, commands in the phone, reports on memory and CPU, installing apps, installing and starting a new version.

## Security

- Without `switch/NX2Phone-Dev/bridge/key` the console listens to nobody. The key (32 random bytes) is made on the PC with
  `nx2phone.py makekey` and lies there in `~/.config/nx2phone/key`.
- TLS 1.2, and both sides prove themselves with this key. Only in the local network; the console opens no connection itself.
- On the card, only the program's own folder, the folder of the release version beside it (without its data) and
  `NX2Diagnostics/NX2Phone` can be reached.

## Limits

- If the game crashes, the connection is gone as well. NX2Phone Dev then has to be started by hand. The log is on the card.
- `disk/root.*` and `disk/data.*` are open while the phone runs. That is why a new disk is put in at the next start.

## Installing a whole version

`tools/release/package.sh` builds both editions with their disk from what is committed.

**Without a cable:** `nx2phone.py update <package folder>` sends the running Dev version only what is new on the disk
(`tools/release/update.py`, mostly a few hundred MiB) and restarts it. Before it opens the disk it puts the new parts into
both versions (`stage/update.c`). Nothing has changed until then, and if it is interrupted, the next start does it again.
After that, `nx2phone.py verify` compares every file on the card. The package that is on the card still has to be beside the
new one.

**With a cable:** while the console's USB view (MTP) is open, `tools/release/install_usb.py <package folder>` copies it to the
card: first under a new name, read back and compared, then swapped. `data.*`, the phone's data, stays as it is.

A new program alone: `nx2phone.py new <file.nro>`.

## In the simulator

`tools/dev/sim.sh <folder with root.*> <folder with data.*>` starts the whole phone on the PC.
With `NX2PHONE_IP=127.0.0.1`, `nx2phone.py` talks to it as it does to the console.

- **Without Wi-Fi:** while the file `net-off` is in the work folder, the console has no network, as after sleep mode.
- **With the console's memory card:** `NX2SIM_SD_LAT_US=740 NX2SIM_SD_BW_MBPS=51`, from 98 measured points: 0.74 ms for each
  access and 19.5 ms for each MiB. Without it the PC's disk is so fast that slow starts are not noticed.
- **What is read?** `NX2SIM_BLK_TRACE=<file>` writes down every access, `tools/disk/reads.py` names the files.
- **A crash without a report:** the console ends the game at every memory fault without asking us. `nx2phone.py record on`
  keeps every system call of every thread. Cause the crash, start again, get `05_flight.bin` and `master.log` from
  `diag/<run>` and read them with `tools/flight.py <folder>`.
- **Why did a program end?** `tools/analyze/why.py <run>` names each one with the last lines before it.
- **What does a program wait for when it starts?** `nx2phone.py record on`, then `tools/waiting.py <run>`: for each program the
  time in system calls, computing and waiting.
- **Has compiled code become slower?** `tests/speed/build.sh "" "--inline-max-code-units=8"` measures seven kinds of work.
- **Does something lose memory?** `nx2phone.py status` keeps count: `host_used_mib` is our own part with the graphics driver,
  `graphics_…` and `picture_buffers` are the objects of all programs. They have to go back after an app has ended.
- **Does an app find what every real device has?** `tests/services/build.sh` builds a test app, starts it in the running phone and
  asks for all official services, for Wi-Fi and for RenderScript.
- **With an empty file cache:** `nx2phone.py sh 'echo 3 > /proc/sys/vm/drop_caches'` before starting an app.
