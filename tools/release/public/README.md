# NX2Phone @VERSION@

**LineageOS 24.0 (Android 17) on Nintendo Switch 2, as a homebrew application**

**Project maintainer: EreCore (Dean Schroeder)**

NX2Phone is an **independent open-source homebrew project**. It runs an **unofficial, modified build of LineageOS 24.0 (Android 17)** natively inside a host title's process on a Nintendo Switch 2. **Nothing is emulated and nothing is streamed:** 64-bit ARM (`arm64-v8a`) Android apps and games execute directly on the Switch 2's six CPU cores, a Linux 6.18 kernel runs beside them as a library, and the console's graphics chip draws the picture through OpenGL ES (OunceVK). The console's system software stays untouched, and the microSD card needs no extra partition.

It is not affiliated with, endorsed by, or sponsored by Nintendo, Google, the LineageOS project, the Linux Foundation, Mozilla, F-Droid, NVIDIA, or any other third party. Please do not report NX2Phone problems to LineageOS, F-Droid, or Mozilla.

> **This is a first public version.** Expect mistakes. Because everything runs inside one host process, apps are not isolated from each other as on a retail phone — do not use NX2Phone for banking, passwords, or anything sensitive.

## What works

- Native execution of 64-bit (`arm64-v8a`) and architecture-independent Android apps and games
- Normal boot to the home screen in about 26 to 30 seconds on the console
- GPU-accelerated OpenGL ES rendering, video playback, and sound
- **F-Droid 2.0.3** (open-source app store without an account) and **Fennec 162.0.1** (Firefox-based browser with add-ons such as uBlock Origin), both installed automatically on first boot
- Sideloading your own `.apk`, `.xapk`, `.apks`, or `.apkm` packages from the microSD card
- Multi-touch screen, Joy-Con / Pro Controller, USB mouse and keyboard, and the on-screen keyboard
- Handheld motion-sensor rotation (portrait games fill the screen when you hold the console upright) and docked TV output
- Outbound internet through the console's Wi-Fi connection

## What does not work yet

- **Google Play Services / Play Integrity:** proprietary Google files are intentionally excluded (all 87 listed in `tools/disk/selection/proprietary.txt`). Apps that require Play Services or device certification do not work.
- **Runtime machine-code generation (JIT):** Horizon does not allow writable-and-executable code generation at runtime. Java apps are compiled ahead of time; web pages work in Fennec and WebView, but JavaScript runs interpreted and is slower than on a phone, and WebAssembly and WebGL are missing.
- **32-bit-only (`armeabi-v7a`) apps** and **Vulkan Android apps** (only OpenGL ES is exposed to apps).
- **Hardware not present or not exposed:** camera, Bluetooth, GPS, phone calls, and copy-protected (DRM) video.

## Download and installation

### Requirements

- A **Nintendo Switch 2** that can already start homebrew applications (`.nro` files). NX2Phone does not include, provide, or explain any tool for this.
- A **compatible host title** through which you open the homebrew menu. NX2Phone checks the host title's resources rather than only its title ID — requiring **at least ~8.8 GiB of memory (`8800 MiB`), 64 MiB of system-resource memory, and 6 CPU cores** — and relies on the standard thread limit:
  - **Mario Kart World** has been tested and works (tested with title IDs `0400c3f00006e000` and `0400f38d23623000`).
  - Other Switch 2 titles that provide the same memory, system-resource, 6-core, and thread limits — for example, ***The Legend of Zelda: Ocarina of Time* for Nintendo Switch 2** is a likely candidate — should work as well, though **only Mario Kart World has been tested so far**.
- A **FAT32 or exFAT microSD card** with at least **8 GB** of free space (more if you install many apps and games; `disk/data.*` grows automatically in 1 GiB steps when full).

### Step 1: Verify and unpack

Compare `NX2Phone-@VERSION@.zip` against `NX2Phone-@VERSION@.zip.sha256` (`sha256sum -c NX2Phone-@VERSION@.zip.sha256`). Inside the archive, `SHA256SUMS` lists the checksum of every extracted file (`sha256sum -c SHA256SUMS`).

### Step 2: Copy onto the microSD card

Switch the console **completely off** and insert its microSD card into your computer. Extract the archive to the **top level of the microSD card**, not into an extra subfolder:

- **Windows:** right-click `NX2Phone-@VERSION@.zip` and choose **Extract All**. Replace the suggested folder ending in `NX2Phone-@VERSION@` with the drive letter of your microSD card, for example `E:\`.
- **macOS:** open the ZIP. Inside the extracted folder, open `switch` and copy the folder `NX2Phone` into the `switch` folder on your card (or copy the whole `switch` folder if the card has none yet).
- **Linux:** `unzip NX2Phone-@VERSION@.zip -d /path/to/the/card`

This takes a few minutes because the extracted archive is around 4.6 GB (about 4.4 GB for the disk files). Existing homebrew on your card stays untouched. The reference documents at the top level of the ZIP (`README.md`, `SOURCE_ACCESS.md`, `PACKAGE_MANIFEST.txt`, `SHA256SUMS`) can remain on your computer.

### Step 3: Check the folder layout

```text
sdmc:/                         the top level of the microSD card
└── switch/
    └── NX2Phone/
        ├── NX2Phone.nro       the program
        ├── LICENSE            GNU GPL version 2
        ├── THIRD_PARTY_NOTICES.md
        ├── CHANGES.md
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
        └── licenses/          full license texts and Android notices
```

| | |
|---|---|
| ✅ right | `sdmc:/switch/NX2Phone/NX2Phone.nro` |
| ❌ one folder too many | `sdmc:/NX2Phone-@VERSION@/switch/NX2Phone/NX2Phone.nro` |
| ❌ one folder too many | `sdmc:/switch/switch/NX2Phone/NX2Phone.nro` |

If there is an extra folder, move `NX2Phone` directly into `sdmc:/switch/`.

### Step 4: Start (and the 2-minute first-boot rule)

1. Eject the microSD card safely on your computer, insert it into the powered-off Switch 2, and power the console on.
2. Start your host title (e.g. **Mario Kart World**), open the homebrew menu through it, and choose **NX2Phone**.
3. **First boot — wait 2 minutes without pressing anything:** on the very first boot, wait **2 minutes without pressing any buttons or touching the screen — even if the home screen is already visible.** In the background, NX2Phone completes first-boot setup and installs **F-Droid** and **Fennec**. Only start using the controls afterwards.
4. Later starts reach the home screen in about 26 to 30 seconds. Internet uses the console's existing Wi-Fi automatically (Android sees it as a wired connection). If Wi-Fi does not reconnect after sleep mode, press the HOME button and reconnect under *System Settings → Internet*.

### Step 5: Quit

Hold **Plus** for **three seconds**. Wait until the console returns to the homebrew menu before powering off.

### Updating an existing installation

Replace everything in `sdmc:/switch/NX2Phone/` **except** `disk/data.*` (`data.000`, `data.001`, ...). Those files store your apps, settings, and files; replacing them resets NX2Phone.

## Controls and Quick Settings (Control Center)

### Control Center / Quick Settings

Press **Minus** (or swipe down from the top status bar) to open Notifications & Quick Settings:

- **`Input` tile** *(shown as **Controller** / **Touch** / **Both**; cycles **Controller only** → **Touch only** → **Both**)*:
  - Starts in **Controller only** mode by default (tile label **`Controller`** / *Controller only*) so handheld grips do not trigger accidental touches.
  - Tap the tile to enable **Touch only** (**`Touch`** — real multi-touch screen, handheld controller disabled) or **Both** (**`Both`** — controller and touchscreen together).
  - **Safety unlock:** if you are in **Touch only** mode and want the controller back without touching the screen, press **Minus + L + R** together to re-enable the controller immediately. When docked on a TV, the controller stays active automatically.
- **`Auto-rotate` toggle**:
  - Switches automatic screen rotation on or off.
  - When enabled in handheld mode, portrait apps and games fill the whole screen when you hold the console upright. When off, the current orientation stays locked.
  - When docked on a TV, automatic rotation is off; press **Minus + D-Pad Right** to rotate manually.

### Button and input mapping

| Action | Input |
|---|---|
| Move pointer | **Left stick** |
| Scroll | **Right stick** |
| Tap / left click | **A** or **ZR** (or touchscreen when Touch / Both is active) |
| Right click | **L** |
| Back | **B** |
| Home screen | **R** |
| All apps | **X** |
| Open apps (overview) | **Y** |
| Notifications & Quick Settings | **Minus** (tap) |
| Home / Back / Open apps (any mode, including games) | **Minus + A** / **Minus + B** / **Minus + X** |
| Toggle cursor mode / gamepad mode | **Minus + Y** |
| Volume up / down / mute | **Minus + D-Pad Up / Down / Left** |
| Rotate screen manually | **Minus + D-Pad Right** |
| Re-enable controller in Touch-only mode | **Minus + L + R** |
| Leave NX2Phone cleanly | Hold **Plus** for 3 seconds |

When a game is in the foreground, NX2Phone enables game mode (D-Pad sends touch swipes, **Y** sends a double-tap, and single-button **R** / **X** / **Y** shortcuts are disabled; **B** stays Back and **Minus + A** / **Minus + X** still open Home / Overview). A USB mouse and keyboard also work alongside the on-screen keyboard.

## Your own apps and games

Copy `.apk`, `.xapk`, `.apks`, or `.apkm` files (or a subfolder containing split APK files) into `sdmc:/switch/NX2Phone/apps/` and start NX2Phone. They are installed automatically after the home screen appears, and `apps/RESULT.txt` reports the result. Only install apps that you trust and are allowed to use.

## What it writes and sends

- It writes only to `sdmc:/switch/NX2Phone/` and `sdmc:/NX2Diagnostics/NX2Phone/` on the microSD card. Console system memory is never touched.
- `sdmc:/NX2Diagnostics/NX2Phone/` holds a short diagnostic log of each run. Sign-in tokens and email addresses are hidden in it, **but review it before sharing.**
- There is no telemetry, and LineageOS statistics are disabled. NX2Phone queries public NTP time servers for the clock, and Android checks connectivity against Google's standard connectivity check URL just as stock LineageOS does.

## Licenses and source code

NX2Phone's own source code is licensed under the **GNU GPL, version 2 or later**; because `NX2Phone.nro` includes the Linux 6.18 kernel (GPL-2.0-only), the combined program is distributed under the **GNU GPL, version 2** (`switch/NX2Phone/LICENSE`). Everything else keeps its own license: see `switch/NX2Phone/THIRD_PARTY_NOTICES.md` and `switch/NX2Phone/licenses/`. On the phone itself, Android notices are under *Settings → About → Legal information*. `SOURCE_ACCESS.md` lists every source archive of this release and how to verify them with `SOURCES-SHA256SUMS`.

No proprietary files of Google or of any device maker are included: all 87 proprietary files from the official LineageOS package were left out, and `switch/NX2Phone/CHANGES.md` lists every change made.

Android is a trademark of Google LLC. The Android robot is reproduced or modified from work created and shared by Google and used according to terms described in the [Creative Commons 3.0 Attribution License](https://creativecommons.org/licenses/by/3.0/). Linux® is the registered trademark of Linus Torvalds in the U.S. and other countries. Firefox® is a trademark of the Mozilla Foundation. Nintendo Switch, Mario Kart, and The Legend of Zelda are trademarks of Nintendo. All other names belong to their owners and are used only to say what is meant.
