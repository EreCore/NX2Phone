# NX2Phone

**LineageOS 24.0 (Android 17) on Nintendo Switch 2, as a homebrew application.**

NX2Phone is a homebrew application that runs an unofficial, modified build of LineageOS 24.0 (Android 17) natively on the Nintendo Switch 2. **It is not an emulator and nothing is streamed:** 64-bit ARM apps and games execute directly on the Switch 2 processor (six cores), a Linux 6.18 kernel runs beside them as a library, and the console's graphics chip draws the picture through OpenGL ES. The console's system software stays untouched, and the microSD card needs no extra partition.

> [!IMPORTANT]
> **You only need one file: [`NX2Phone-0.1.0.zip`](https://github.com/EreCore/NX2Phone/releases/download/v0.1.0/NX2Phone-0.1.0.zip).** Extract it to your microSD card and start. The complete Android system is inside.
>
> The other files on the release page are checksums and the source code that the licenses ask for. They are for developers. "Source code (zip)" is not the program either. → [Step by step](#download-and-installation)

[What it is](#what-it-is-and-what-it-is-not) · [Installation](#download-and-installation) · [Controls & Quick Settings](#controls-and-quick-settings) · [What works](#what-works) · [Known limits](#known-limits) · [Architecture](docs/architecture.md) · [All releases](https://github.com/EreCore/NX2Phone/releases) · [Building from source](BUILDING.md)

![NX2Phone running LineageOS 24.0 (Android 17) natively on a Nintendo Switch 2](docs/images/console-home.jpg)

| Boot animation | About tablet (Android 17) | System & input settings |
|---|---|---|
| ![NX2Phone boot animation on Nintendo Switch 2](docs/images/console-boot.jpg) | ![About tablet showing NX2Phone and Android 17](docs/images/console-about.jpg) | ![System settings showing Keyboard, Mouse and Game Controller](docs/images/console-system.jpg) |

*Taken on a Nintendo Switch 2 running NX2Phone 0.1.0.*

| F-Droid 2.0.3 (on console) | Calendar (simulator) | Calculator (simulator) |
|---|---|---|
| ![F-Droid 2.0.3 running on Nintendo Switch 2](docs/images/fdroid.png) | ![Calendar (Etar) in the simulator](docs/images/calendar.png) | ![Calculator in the simulator](docs/images/calculator.png) |

*Direct framebuffer screenshots: F-Droid 2.0.3 captured on the Switch 2; Calendar and Calculator captured in the PC simulator.*

## What it is (and what it is not)

**What NX2Phone is:**

- **Native execution on Switch 2 hardware.** Android's 64-bit ARM (`arm64-v8a`) binaries, system services, apps, and games run directly on the Switch 2's six CPU cores. OpenGL ES rendering runs on the console's own GPU through OunceVK.
- **A complete Android 17 environment in one ZIP.** Based on the official LineageOS 24.0 package for the Pixel Tablet (`tangorpro`), stripped of all 87 proprietary Google files (`tools/disk/selection/proprietary.txt`) and paired with a Linux 6.18 kernel library adapted from [NX2PC](https://github.com/EreCore/NX2PC).
- **Apps and games ready out of the box.** Comes with **F-Droid** (open-source app store, no account required) and **Fennec** (Firefox-based browser with extension support such as uBlock Origin), plus automatic sideloading of your own `.apk`, `.xapk`, `.apks`, and `.apkm` packages from the microSD card.
- **Non-invasive homebrew.** Runs inside a host title's process and writes only to `sdmc:/switch/NX2Phone/` and `sdmc:/NX2Diagnostics/NX2Phone/`. Console system memory and firmware are never touched.

**What NX2Phone is NOT:**

- **Not an emulator.** There is no CPU emulation, no virtual machine, and no Android running on a PC being streamed to the console.
- **Not a custom firmware or dual-boot OS.** It launches as a regular `.nro` homebrew application and returns cleanly to the homebrew menu when you quit.
- **Not Google-certified Android.** Google Play Services and proprietary vendor blobs are intentionally excluded. Apps that require Play Services or Play Integrity checks will not run.
- **Not sandboxed like a retail phone.** Because everything shares the host title's single Horizon process, Android apps are not isolated from each other at the hardware/MMU level. Do not use NX2Phone for banking, passwords, or sensitive accounts.

## What went into 0.1.0

Getting a full Android 17 userspace (`init`, `SurfaceFlinger`, `Zygote`, `system_server`, `SystemUI`, and apps) to boot and run apps and games inside a single Switch 2 game process required building or adapting every layer below Android:

- **In-process Linux 6.18 kernel & AArch64 guest runtime** (adapted from NX2PC 0.5.5) with Binder, ext4, NAT networking, and safe guest-pointer validation (`EFAULT` instead of crashing the host process).
- **Cooperative fibers** mapping Android's 1,000+ threads onto Horizon's 128-thread limit with priority-aware scheduling (`rt/proc/fiber.h`, `rt/proc/turns.c`).
- **Pre-compiled Android runtime (ART) without JIT**, because Horizon does not allow writable-and-executable runtime code generation (`os/patches/`, `tools/art/`).
- **GPU-accelerated graphics, audio, input, and sensors** via custom HAL services (`guest/`): OpenGL ES over OunceVK, audio output, multi-touch + controller + USB mouse/keyboard input, handheld motion-sensor rotation, and a zero-overhead Quick Settings `Input` tile inside `SystemUI`.
- **Memory guard and app mode** (`stage/memory.c`, `stage/front.c`) that pauses or trims background services while an app or game is open so heavy 3D games have room to run, plus an automatically growing `/data` disk (`data.000`, growing in 1 GiB steps when needed).

See [docs/architecture.md](docs/architecture.md) and [docs/memory.md](docs/memory.md) for the technical details.

### Measured on the console

| Version 0.1.0 | Opens in | Frames per second | Notes |
|---|---:|---:|---|
| Home screen (normal boot) | ~26 s | – | ~60 s on the first boot after installation/update |
| F-Droid | 2.2 to 2.3 s | – | |
| Fennec, long Wikipedia page | 3.9 to 4.9 s | ~58 | scrolling |
| Two third-party Android games (not included) | 3.6 to 6.0 s | up to 58–59 | OpenGL ES on GPU, sound |

- **Free memory:** about **1.9 GiB** free on the home screen at rest, and **500 to 770 MiB** free while a game is running.
- **Clean exit:** zero crashes, zero memory faults, and clean return to the homebrew menu.

*Measured on 30 December 2026 on a Nintendo Switch 2 with Mario Kart World as the host title (Dev edition, revision `3a9a8c25`).*

## Download and installation

**No Linux PC, no installer script, no repartitioning.** The complete Android system is inside the ZIP file. Any computer that can extract a ZIP file will do.

**You need:**

- A **Nintendo Switch 2** that can already start homebrew applications (`.nro` files). NX2Phone does not include, provide, or explain any tool for this.
- A **compatible host title** through which you open the homebrew menu. NX2Phone checks the host title's resources rather than only its title ID — requiring **at least ~8.8 GiB of memory (`8800 MiB`), 64 MiB of system-resource memory, and 6 CPU cores** — and relies on the standard thread limit:
  - **Mario Kart World** has been tested and works.
  - Other Switch 2 titles that provide the same memory, system-resource, 6-core, and thread limits should work as well — for example, ***The Legend of Zelda: Ocarina of Time* for Nintendo Switch 2** is a likely candidate — though **only Mario Kart World has been tested so far**.
- A **FAT32 or exFAT microSD card** with at least **8 GB** of free space (more if you plan to install large apps and games; `data.*` grows automatically in 1 GiB steps when it fills up).

### 1. Download

Download **[`NX2Phone-0.1.0.zip`](https://github.com/EreCore/NX2Phone/releases/download/v0.1.0/NX2Phone-0.1.0.zip)** (~1.4 GB). You do not need any other file from the release page, and not "Source code (zip)" either.

Checking the download is optional: run `sha256sum -c NX2Phone-0.1.0.zip.sha256` beside the ZIP. `SHA256SUMS` inside the archive lists the checksum of every extracted file.

### 2. Put it on the microSD card

Switch the console **completely off** and put its microSD card into your computer. Extract the ZIP to the **top level of the card**, not into a new subfolder:

- **Windows:** right-click `NX2Phone-0.1.0.zip` and choose **Extract All**. Windows suggests a folder ending in `NX2Phone-0.1.0`. Replace the whole path with the drive letter of the card, for example `E:\`.
- **macOS:** open the ZIP. In the extracted folder, open `switch` and copy the folder `NX2Phone` into the `switch` folder on the card. If the card has no `switch` folder yet, copy the whole `switch` folder to the top level of the card.
- **Linux:** `unzip NX2Phone-0.1.0.zip -d /path/to/the/card`

This takes a few minutes because the extracted files are around 4.6 GB (about 4.4 GB for the disk files). Other homebrew on the card stays as it is. The top-level reference files (`README.md`, `SOURCE_ACCESS.md`, `PACKAGE_MANIFEST.txt`, `SHA256SUMS`) can stay on your computer or on the card — they do not interfere.

### 3. Check that it is in the right place

```text
sdmc:/                         the top level of the microSD card
└── switch/
    └── NX2Phone/
        ├── NX2Phone.nro       the program
        ├── disk/
        │   ├── root.000       the Android system (read-only, three files)
        │   ├── root.001
        │   ├── root.002
        │   ├── data.000       your apps, settings and files (grows as needed)
        │   ├── start.pak      boot preload cache
        │   ├── apps.pak       shared app preload cache
        │   └── start.ani      boot animation
        ├── apps/
        │   ├── F-Droid.apk    installed automatically on first boot
        │   ├── Fennec.apk     installed automatically on first boot
        │   └── APPS.txt
        └── licenses/
```

| | |
|---|---|
| ✅ right | `sdmc:/switch/NX2Phone/NX2Phone.nro` |
| ❌ one folder too many | `sdmc:/NX2Phone-0.1.0/switch/NX2Phone/NX2Phone.nro` |
| ❌ one folder too many | `sdmc:/switch/switch/NX2Phone/NX2Phone.nro` |

If there is a folder too many, move the folder `NX2Phone` directly into `sdmc:/switch/`.

### 4. Start

1. Eject the microSD card safely on your computer, insert it into the powered-off Switch 2, and power the console on.
2. Start your host title (e.g. **Mario Kart World**), open the homebrew menu through it, and launch **NX2Phone**.
3. You will see brief boot text, then the NX2Phone boot animation, and then the Android home screen. On the first boot, NX2Phone automatically takes the language and time zone from the console.

> [!IMPORTANT]
> **First boot — wait 2 minutes without pressing anything.**
> On the very first boot, wait **2 minutes without pressing any buttons or touching the screen — even if the home screen is already visible.** In the background, NX2Phone finishes initial setup and installs **F-Droid** and **Fennec**. Only start using the controls after those 2 minutes have passed.

Later starts skip first-boot installation and reach the home screen in about 26 to 30 seconds. Internet works automatically through the console's existing Wi-Fi connection (Android sees it as a wired Ethernet connection; nothing to set up).

### 5. Quit

Hold **Plus** for **three seconds**. Wait until the console returns cleanly to the homebrew menu before powering off.

### Updating an existing installation

Replace everything in `sdmc:/switch/NX2Phone/` **except** `disk/data.*` (there may be `data.000`, `data.001`, ...). Those files hold all of your installed apps, settings, and personal files; replacing them resets NX2Phone to a fresh installation.

## Controls and Quick Settings

### Control Center / Quick Settings

Open Quick Settings (Control Center) by pressing **Minus** on the controller or swiping down from the top status bar:

- **`Input` tile** *(shown as **Controller** / **Touch** / **Both**; cycles **Controller only** → **Touch only** → **Both**)*:
  - NX2Phone starts in **Controller only** mode by default (tile label **`Controller`** / *Controller only*) so your hands do not trigger accidental touches while holding the console.
  - Tap the tile to cycle to **Touch only** (**`Touch`** — real multi-touch on the Switch 2 screen, handheld controller ignored) or **Both** (**`Both`** — controller and touchscreen active at the same time).
  - **Safety unlock:** if you switch to **Touch only** and want the controller back without touching the screen, press **Minus + L + R** together to re-enable the controller immediately. When docked on a TV, the controller stays active automatically.
- **`Auto-rotate` toggle**:
  - Switches automatic screen rotation on or off.
  - When **on** in handheld mode, the display rotates with the console's motion sensor and portrait apps and games fill the whole screen when you hold the Switch 2 upright.
  - When **off**, the screen stays locked in its current orientation.
  - When docked on a TV, automatic rotation is off; press **Minus + D-Pad Right** to rotate the picture manually.

### Controller, touch, mouse and keyboard

| Action | Input |
|---|---|
| Move pointer | **Left stick** |
| Scroll | **Right stick** |
| Tap / left click | **A** or **ZR** (or touchscreen when Touch / Both is enabled) |
| Right click | **L** |
| Back | **B** |
| Home screen | **R** |
| All apps | **X** |
| Open apps (overview) | **Y** |
| Notifications & Quick Settings | **Minus** (tap) |
| Home / Back / Open apps (works in any mode, including games) | **Minus + A** / **Minus + B** / **Minus + X** |
| Toggle cursor mode / gamepad mode | **Minus + Y** |
| Volume up / down / mute | **Minus + D-Pad Up / Down / Left** |
| Rotate screen manually | **Minus + D-Pad Right** |
| Re-enable controller in Touch-only mode | **Minus + L + R** |
| Quit NX2Phone cleanly | Hold **Plus** for 3 seconds |

- **Game mode:** when an Android game is in the foreground, NX2Phone automatically enables game mode, where the D-Pad sends touch swipe gestures, **Y** sends a double-tap, and single-button **R** / **X** / **Y** navigation shortcuts are disabled so gameplay does not accidentally leave the game (**B** stays Back; use **Minus + A** for Home or **Minus + X** for Open apps).
- **USB mouse and keyboard** work out of the box, and Android's on-screen keyboard works alongside them.

## Installing apps and games

- **F-Droid (included):** open **F-Droid** from the app drawer to browse and install open-source Android apps without an account.
- **Fennec (included):** a Firefox-based browser without Mozilla branding. Add-ons such as uBlock Origin can be installed under *Menu → Extensions*.
- **Your own apps and games (sideloading):**
  1. Copy `.apk`, `.xapk`, `.apks`, or `.apkm` files (or a subfolder containing split APK files such as `base.apk` + `split_config.arm64_v8a.apk`) into `sdmc:/switch/NX2Phone/apps/`.
  2. Start NX2Phone. Once the home screen appears, NX2Phone installs every new package automatically.
  3. Check `sdmc:/switch/NX2Phone/apps/RESULT.txt` to see whether each installation succeeded.
  4. Only install apps that you trust and are legally allowed to use.

## What works

- Native 64-bit (`arm64-v8a`) and architecture-independent Android apps and games
- GPU-accelerated OpenGL ES rendering and video playback
- Audio output
- Multi-touch screen, Joy-Con / Pro Controller, USB mouse and keyboard, on-screen keyboard
- Handheld motion-sensor rotation (portrait and landscape) and docked TV output
- Outbound internet through the console's Wi-Fi connection (including automatic reconnect after sleep mode; if that fails, press the HOME button and reconnect in *System Settings → Internet*)
- F-Droid, Fennec, built-in LineageOS apps (Files, Gallery, Twelve music player, Etar calendar, Calculator, Clock, Settings), and Android System WebView inside apps

| Does not work yet | Why |
|---|---|
| Apps requiring Google Play Services or Play Integrity | Proprietary Google services are not included. |
| Fast JavaScript JIT, WebAssembly, and WebGL | Horizon does not allow writable-and-executable code generation at runtime. Java apps are compiled ahead of time; web pages work in Fennec and WebView, but JavaScript runs interpreted and is slower than on a phone. |
| 32-bit-only (`armeabi-v7a`) apps | Only 64-bit ARM (`arm64-v8a`) native code is supported. |
| Vulkan Android apps | Only OpenGL ES is exposed to Android apps. |
| Camera, Bluetooth, GPS, phone calls, DRM/copy-protected video | Not present or not exposed to homebrew on the console. |

## Known limits

- **First public version (0.1.0):** expect bugs and rough edges.
- **Security / no app sandbox:** all Android processes share a single host process and address space. Apps are not isolated from each other as on a real phone. Do not sign in to banking apps or sensitive accounts, and only install apps you trust.
- **Network:** outbound connections work, but other devices on your network cannot connect inward to servers running inside NX2Phone.
- **Memory management:** while an app or game is open, NX2Phone stops background services it does not need (music and active downloads keep running). Returning to the home screen from a large game can take about two seconds if the launcher had to be freed.
- **Storage:** `disk/data.*` grows automatically in 1 GiB chunks when full and does not shrink again.
- **Host title compatibility:** only *Mario Kart World* has been tested on hardware so far. Other Switch 2 titles meeting the memory (~8.8+ GiB), system-resource (64 MiB), 6-core, and thread limits are accepted automatically but remain untested.

## Reporting a problem

Open an [issue](https://github.com/EreCore/NX2Phone/issues) with your firmware version, the host title you launched from, and what happened last. NX2Phone writes logs to `sdmc:/NX2Diagnostics/NX2Phone/` on the microSD card. Sign-in tokens and email addresses are redacted, **but always review a log before uploading it.** NX2Phone has no telemetry and never sends anything by itself.

Please do **not** report NX2Phone problems to the LineageOS project, F-Droid, or Mozilla.

## Development and AI assistance

NX2Phone was initiated and is maintained by **EreCore (Dean Schroeder)**.

The project is developed through human-directed engineering and AI-assisted software development. AI tools used during development include Anthropic Claude Code, OpenAI Codex, OpenAI ChatGPT, and Google Antigravity / Gemini. They have assisted with implementation, debugging, performance optimization, testing, technical research, and documentation. EreCore oversees project direction, architectural decisions, hardware validation, and release management.

The source code of this release is at tag [`v0.1.0`](https://github.com/EreCore/NX2Phone/tree/v0.1.0). See [BUILDING.md](BUILDING.md) to build from source, and [docs/dev.md](docs/dev.md) for the PC simulator and Dev bridge.

## License and credits

NX2Phone's own source code is licensed under the **GNU GPL, version 2 or later**. Because `NX2Phone.nro` links the Linux 6.18 kernel (GPL-2.0-only) as a library, the combined console program is distributed under the **GNU GPL, version 2** ([LICENSE](LICENSE)). The Android system disk, F-Droid, and Fennec remain separate works under their respective licenses. Full third-party notices and license texts are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and inside the release archive (`switch/NX2Phone/licenses/`); changes made to LineageOS are listed in [CHANGES.md](CHANGES.md), and all corresponding source archives are indexed in `SOURCE_ACCESS.md` on the release page.

NX2Phone is built on the work of the developers of Linux and LKL, LineageOS, the Android Open Source Project, F-Droid, Fennec F-Droid, OunceVK, Mesa, devkitPro, libounce, libnx, NX2PC, and many others.

NX2Phone is an independent project. It is not affiliated with, endorsed by, or sponsored by Nintendo, Google, the LineageOS project, the Linux Foundation, Linus Torvalds, Mozilla, F-Droid, NVIDIA, or the makers of any games named here. Android is a trademark of Google LLC. The Android robot is reproduced or modified from work created and shared by Google and used according to terms described in the [Creative Commons 3.0 Attribution License](https://creativecommons.org/licenses/by/3.0/). Linux® is the registered trademark of Linus Torvalds in the U.S. and other countries. Firefox® is a trademark of the Mozilla Foundation. Nintendo Switch, Mario Kart, and The Legend of Zelda are trademarks of Nintendo. All other names belong to their owners. The software is experimental and comes without any warranty.
