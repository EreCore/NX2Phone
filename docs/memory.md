# Where the memory goes

Project maintainer: EreCore (Dean Schroeder)

Measured on the Switch 2 on 29 and 30 December 2026. Mario Kart World gives us 8.6 GB. Fixed parts of it are the kernel
(544 MiB, `s5/main.c`) and the graphics driver with a reserve (1664 MiB, `host/horizon/horizon.c`). The rest is for Android.

**The difference from a phone:** everything runs in one process and without page faults. What is mapped has to be there
completely, and each program has its own copies of its libraries. So every MiB counts that is mapped "just in case".

To look: `nx2phone.py memory`. In the log, `[3060]` names each program, `[3077]` the shared memory by name, and `[3069]` the
space below 4 GiB that every Java program needs in one piece (200 MiB).

## What became smaller

| What | Before | After | Why this breaks nothing |
|---|---|---|---|
| System properties (getprop) | 194 MiB, and 95 in the kernel | 2 and 2 | Eight pieces of memory instead of 391. Names, types and rules are the same (`tools/disk/properties.py`) |
| The pinner holds home screen and WebView a second time | about 100 MiB | 0 | It protects them from being swapped out, which does not exist here |
| Kernel | 640 MiB | 544 MiB | Exactly what the properties took there |
| Compiled code | 739 MiB on the disk | 529 | Everything is still compiled, only small functions are copied less often (`dalvik.vm.dex2oat-flags`). On the Switch: seven tasks as fast as before (`tests/speed`), cold starts of three apps within 2 % |

The code of large apps became about 35 to 40 % smaller by the last line.

Home screen at rest, all apps compiled: **1940 MiB free instead of 1399**. With a game open, 500 to 770 MiB stay free.
The home screen comes after 26 seconds instead of 28.

## What we looked at and did not do

- **Take something from the graphics part.** In each run more than 250 MiB stayed free there. But the driver needs large
  pieces in one go: with less, the game ended although 318 MiB were still free.
- **The filter `space`.** It does not compile functions above 128 units at all. Without a JIT they would be interpreted.
- **Let background programs compute later.** Tried and removed again: three starts took 30.8 s on average with it and 30.3 s
  without. `rt/proc/turns.c` already shares the cores well.
- **Smaller Java heaps.** 192 MiB for each program are tight already.

## What is left to do

- `zygote64` takes 220 MiB and only starts other programs. A small program of our own could do that.
- The `base.vdex` of large apps is copied at every start (up to 97 MiB, 0.9 s).
