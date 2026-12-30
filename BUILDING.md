# Building NX2Phone from source

**Project maintainer: EreCore (Dean Schroeder)**

This guide covers building the NX2Phone homebrew programs (`NX2Phone.nro`, `NX2Phone-Dev.nro`, and the layer test stages), the in-process Linux 6.18 kernel, the patched Android Java runtime (ART), and the system disk. For installation and usage on a Nintendo Switch 2, see [README.md](README.md).

## Programs

| Program | What it is |
|---|---|
| `NX2Phone.nro` | the release build, writes minimal diagnostic logs |
| `NX2Phone-Dev.nro` | the same system, plus a key-authenticated local PC bridge for live logs, screenshots, input and OTA updates ([docs/dev.md](docs/dev.md)) |
| `NX2Phone-S0` to `-S4` | incremental tests of the individual layers, from hardware probes to the first frame |

All programs write only to their own folder and `sdmc:/NX2Diagnostics/NX2Phone/`. No telemetry. The system disk is an unofficial, modified build of LineageOS 24.0 (Android 17), built from the official Pixel Tablet package without the 87 proprietary Google files listed in `tools/disk/selection/proprietary.txt`.

## Build commands

```bash
tools/build/build.sh host      # unit tests on the PC
tools/build/build.sh sim       # AArch64 build under QEMU with Horizon's limits
tools/build/build.sh switch2   # Nintendo Switch 2 NROs
ctest --test-dir build-host -j 12
tools/release/package.sh       # both editions with their disk, ready for the microSD card
```

`tools/kernel/kernel.sh build` builds the Linux 6.18 kernel library in `kernel-tree/`.
`tools/art/build.sh` builds the patched Android Java runtime (ART) and Bionic allocator in `build-art/`.

## External dependencies

Third-party inputs live in `external/`, which is not part of this repository. Exact versions and corresponding source archives for a release are listed in `SOURCE_ACCESS.md` (and `tools/release/public/sources.tsv`).

| In `external/` | What it is |
|---|---|
| `package/` | the official LineageOS 24.0 package for the Pixel Tablet (`tangorpro`), unpacked with `tools/disk/payload.py` and `tools/disk/unpack.py` |
| `toolchain/` | `opt/devkitpro` with devkitA64 (GCC 15.2.0-7, newlib 4.6.0.20260123-4) and libounce 20261127; `host/usr/bin` with an AArch64 Linux GCC and QEMU |
| `ouncevk-20261123.1/` | OunceVK 20261123.1 (OpenGL ES and Vulkan over Mesa 26.2.2 for Switch 2) |
| `linux/` | git repository with the LKL commit named in `tools/kernel/kernel.sh`; `kernel/` holds the Linux 6.18.71 patch and `kernel/patches/` holds NX2Phone's patches |
| `android_*/` | upstream Android/LineageOS sources used to build the custom services in `guest/` and the patched ART runtime |
| `tools/` | mbedTLS, Android build tools (`d8`, `zipalign`, `aapt2`), the Android NDK, and Mesa for the simulator (`tools/simgraphics/fetch.py`) |
| `apps/` | F-Droid 2.0.3 and Fennec F-Droid 162.0.1, verified against `tools/release/apps.sha256` |

## Repository layout

| Folder | Contents |
|---|---|
| `common/` | project name, version, build ID, and maintainer credit |
| `early/` | entry point, libounce start-up and exit step by step, crash report collection |
| `diag/` | structured logs, black-box flight recorder, watchdog, crash report |
| `probes/` `s1/` `s3/` `s4/` `s5/` | staged test harnesses; `s5/` is the full Android system |
| `stage/` | shared host shell: boot screen, start animation, input control, memory guard, network monitor, app installer, OTA updater |
| `bridge/` | TLS 1.2 local PC bridge, compiled only into `NX2Phone-Dev.nro` |
| `guest/` | custom Android HAL and device services: graphics (EGL/gralloc/composer), audio, sensors, power, Wi-Fi state, SystemUI input tile, `ConsoleService` |
| `os/` | init scripts, system properties, and patches for ART, Bionic, and Scudo |
| `tools/` | build, packaging, and analysis scripts: `disk/` (system disk builder), `art/` (ART compiler), `dev/` (PC client and simulator), `analyze/` (log analyzers), `profile/` (timing), `release/` (packaging and public release pipeline) |
| `host/` `kernel/` `rt/` `gfx/` `term/` | Horizon/simulator host layer, Linux 6.18 LKL, AArch64 guest runtime, graphics bridge, and console terminal (originating from NX2PC 0.5.5, commit `241f60d`, and extended for Android) |

## Further documentation

- [How NX2Phone works](docs/architecture.md)
- [Where the memory goes](docs/memory.md)
- [NX2Phone Dev: PC bridge and simulator](docs/dev.md)
- [Third-party notices and licensing](THIRD_PARTY_NOTICES.md)
- [Changes made to LineageOS](CHANGES.md)
