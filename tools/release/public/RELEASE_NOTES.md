> [!IMPORTANT]
> **You only need one file: [`NX2Phone-@VERSION@.zip`](https://github.com/EreCore/NX2Phone/releases/download/v@VERSION@/NX2Phone-@VERSION@.zip).** Extract it to your microSD card and start. The complete Android system is inside.
>
> The other @OTHER_ASSET_COUNT@ files below are checksums and the source code that the licenses ask for. They are for developers. "Source code (zip)" is not the program either.

**LineageOS 24.0 (Android 17) on Nintendo Switch 2, as a homebrew application.** This is the first public release of NX2Phone.

**Not an emulator, and nothing is streamed:** 64-bit ARM Android apps and games execute directly on the Switch 2 processor (six cores), a Linux 6.18 kernel runs beside them as a library, and the console's graphics chip draws the picture through OpenGL ES (OunceVK). The console's system software stays untouched, and the microSD card needs no extra partition.

> This is a first public version. Expect mistakes, and do not use it for banking or anything sensitive: because everything runs inside one host process, apps are not isolated from each other as on a retail phone.

## What you get

- **Native Android 17 (unofficial, modified LineageOS 24.0)** with GPU-accelerated OpenGL ES, six CPU cores, sound, video, and Wi-Fi internet
- **Real Android apps and games:** runs 64-bit (`arm64-v8a`) and architecture-independent apps and games, plus built-in LineageOS apps and Android System WebView
- **F-Droid 2.0.3** (open-source app store, no account needed) and **Fennec 162.0.1** (Firefox-based browser with add-ons such as uBlock Origin) — both install automatically on the first boot
- **Easy sideloading:** drop `.apk`, `.xapk`, `.apks`, or `.apkm` files into `sdmc:/switch/NX2Phone/apps/` and start NX2Phone
- **Flexible controls:** Joy-Con / Pro Controller, Switch 2 multi-touch screen, USB mouse and keyboard, on-screen keyboard, plus Quick Settings toggles for **Input** (`Controller only` / `Touch only` / `Both`) and **Auto-rotate**
- **Zero proprietary Google files:** all 87 proprietary Google files from the official package (`tools/disk/selection/proprietary.txt`) are excluded
- **Growing user storage:** `disk/data.*` starts at 1 GiB and automatically grows in 1 GiB steps when full

### Measured on the console

| Version @VERSION@ | Opens in | Frames per second | Notes |
|---|---:|---:|---|
| Home screen (normal boot) | ~26 s | – | ~60 s on first boot after install/update |
| F-Droid | 2.2 to 2.3 s | – | |
| Fennec, long Wikipedia page | 3.9 to 4.9 s | ~58 | scrolling |
| Two third-party Android games (not included) | 3.6 to 6.0 s | up to 58–59 | OpenGL ES on GPU, sound |

- **Free memory:** about **1.9 GiB** free on the home screen at rest, and **500 to 770 MiB** free while a game is open.
- **Clean shutdown:** zero crashes, zero memory faults, clean return to the homebrew menu.

*Measured on 30 December 2026 on a Nintendo Switch 2 with Mario Kart World as the host title (Dev edition, revision `@COMMIT@`).*

## Download and installation

**No Linux PC, no installer script, no repartitioning.** The finished system is inside the ZIP file. Any computer that can open a ZIP file will do.

**You need** a Nintendo Switch 2 that can already start homebrew applications (NX2Phone does not include or explain any tool for this), a **compatible host title** through which you open the homebrew menu, and a FAT32 or exFAT microSD card with at least **8 GB** of free space.

**Compatible host titles:** NX2Phone checks the host title's resources (**at least ~8.8 GiB of memory, 64 MiB of system-resource memory, and 6 CPU cores**) and relies on the standard thread limit. **Mario Kart World** has been tested and works. Other Switch 2 titles that provide the same memory, system-resource, 6-core, and thread limits — such as *The Legend of Zelda: Ocarina of Time* for Nintendo Switch 2 as a likely candidate — should work as well, though **only Mario Kart World has been tested so far**.

**1. Download** [`NX2Phone-@VERSION@.zip`](https://github.com/EreCore/NX2Phone/releases/download/v@VERSION@/NX2Phone-@VERSION@.zip) (@ZIP_SIZE@).

**2. Put it on the microSD card.** Switch the console **completely off** and put its microSD card into your computer. Extract the ZIP to the **top level of the card**, not into a new folder:

- **Windows:** right-click the ZIP and choose **Extract All**. Windows suggests a folder ending in `NX2Phone-@VERSION@`. Replace the whole path with the drive letter of the card, for example `E:\`.
- **macOS:** open the ZIP. In the new folder, open `switch` and copy the folder `NX2Phone` into the `switch` folder on the card. If the card has no `switch` folder yet, copy the whole `switch` folder.
- **Linux:** `unzip NX2Phone-@VERSION@.zip -d /path/to/the/card`

This takes a few minutes because the extracted archive is around 4.6 GB (about 4.4 GB for the disk files). Other homebrew on the card stays as it is.

**3. Check that it is in the right place:**

```text
sdmc:/                         the top level of the microSD card
└── switch/
    └── NX2Phone/
        ├── NX2Phone.nro       the program
        ├── disk/
        │   ├── root.000       the Android system (three files, read-only)
        │   ├── root.001
        │   ├── root.002
        │   ├── data.000       your apps, settings and files
        │   ├── start.pak
        │   ├── apps.pak
        │   └── start.ani
        ├── apps/
        │   ├── F-Droid.apk
        │   ├── Fennec.apk
        │   └── APPS.txt
        └── licenses/
```

| | |
|---|---|
| ✅ right | `sdmc:/switch/NX2Phone/NX2Phone.nro` |
| ❌ one folder too many | `sdmc:/NX2Phone-@VERSION@/switch/NX2Phone/NX2Phone.nro` |
| ❌ one folder too many | `sdmc:/switch/switch/NX2Phone/NX2Phone.nro` |

If there is a folder too many, move the folder `NX2Phone` into `sdmc:/switch/`.

**4. Start (important on the first boot).** Eject the card safely and insert it into the powered-off Switch 2. Open the homebrew menu through your host title (e.g. Mario Kart World) and start **NX2Phone**.

> [!IMPORTANT]
> **On the very first boot, wait 2 minutes without pressing anything — even if the home screen is already visible.** In the background, NX2Phone completes first-boot setup and installs F-Droid and Fennec. Only start using the controls afterwards.

Later starts reach the home screen in about 26 to 30 seconds. Internet works automatically through the console's Wi-Fi connection.

**5. Controls & Quick Settings (Control Center).**
- **Controller:** left stick moves the pointer, right stick scrolls, **A** / **ZR** taps (left click), **L** right-clicks, **B** is Back, **R** is Home, **X** opens All apps, **Y** opens Recent apps, **Minus** opens Notifications & Quick Settings, **Minus + A / B / X** sends Home / Back / Recent apps in any mode (including games, where D-Pad sends swipes and **Y** sends a double-tap), **Minus + Y** toggles cursor/gamepad mode, **Minus + D-Pad Up/Down/Left** controls volume/mute, **Minus + D-Pad Right** rotates the screen manually. USB mouse and keyboard also work.
- **`Input` tile (Quick Settings):** opens in **Controller only** mode by default (shown as **`Controller`** / *Controller only* in Quick Settings). Press **Minus** or swipe down and tap the tile to cycle through **Controller only** (`Controller`) → **Touch only** (`Touch`) → **Both** (`Both`). In Touch-only mode, pressing **Minus + L + R** together immediately re-enables the controller if needed (and when docked on a TV, the controller stays active automatically).
- **`Auto-rotate` toggle (Quick Settings):** switches automatic screen rotation on or off. When enabled in handheld mode, portrait apps and games fill the screen when you hold the console upright.

**6. Quit.** Hold **Plus** for **three seconds**. Wait for the homebrew menu before powering the console off.

**Installing your own apps:** copy `.apk`, `.xapk`, `.apks`, or `.apkm` files (or a folder with split APKs) into `sdmc:/switch/NX2Phone/apps/` and start NX2Phone. Results are written to `apps/RESULT.txt`.

**Updating an existing installation:** replace everything in `sdmc:/switch/NX2Phone/` **except** `disk/data.*` (those files hold your apps, settings, and personal files).

**Checking the download** is optional: run `sha256sum -c NX2Phone-@VERSION@.zip.sha256` beside the ZIP. `SHA256SUMS` lists every file inside it.

## What does not work yet

| Does not work yet | Reason |
|---|---|
| Google Play Services / Play Integrity apps | Proprietary Google services are not included. |
| Fast JavaScript JIT, WebAssembly, WebGL | Horizon does not allow writable-and-executable code generation at runtime. Java apps are pre-compiled ahead of time; web pages run interpreted JS. |
| 32-bit-only (`armeabi-v7a`) apps | Only 64-bit ARM (`arm64-v8a`) and architecture-independent apps run. |
| Vulkan Android apps | Only OpenGL ES is exposed to Android apps. |
| Camera, Bluetooth, GPS, phone calls, copy-protected (DRM) video | Not present or not exposed to homebrew on the console. |

## Known limits

- **Security:** all Android processes share a single host process and address space; apps are not sandboxed from each other as on a retail phone. Do not use banking apps or sensitive accounts, and only install apps you trust.
- **Network:** outbound internet works through the console's Wi-Fi, but other devices cannot connect inward to servers inside NX2Phone. If Wi-Fi drops after sleep mode, press the HOME button and reconnect in *System Settings → Internet*.
- **Host title:** only *Mario Kart World* has been tested on hardware so far; other Switch 2 titles with the same memory (~8.8+ GiB), system-resource (64 MiB), 6-core, and thread limits are accepted automatically but untested.
- **Storage:** `disk/data.*` grows automatically in 1 GiB steps when full and does not shrink again.

## Test status

The build (`@VERSION@`, revision `@COMMIT@`) passed all 170 simulator automated tests and host unit tests, a full 578-second simulator app tour with zero crashes/memory faults/tagged-pointer violations, and a fresh-install release simulation verifying automatic installation of F-Droid and Fennec. On a Nintendo Switch 2 with Mario Kart World on 30 December 2026, the Dev edition of the exact same revision ran F-Droid, Fennec (Wikipedia), and two third-party Android games cleanly with zero crashes and clean return to the homebrew menu. The Release edition (`NX2Phone.nro`, same code without the PC Dev bridge) was installed and SHA-256 verified on the microSD card, passed full fresh-install simulator testing, and booted and ran apps and games cleanly on the maintainer's Nintendo Switch 2.

If something goes wrong, open an [issue](https://github.com/EreCore/NX2Phone/issues). Logs are stored in `sdmc:/NX2Diagnostics/NX2Phone/` on the microSD card. Review logs before uploading them.

## Release files

To use NX2Phone you only need `NX2Phone-@VERSION@.zip`. The source archives are included because the open-source licenses ask for them: they cover NX2Phone's source tree, the patched Linux 6.18.71 kernel library, the devkitA64/libounce/OunceVK toolchain and runtime sources, the copyleft LineageOS/AOSP components (including Fraunhofer FDK AAC and Twelve), F-Droid 2.0.3 corresponding source, and the exact LineageOS build manifest. `SOURCE_ACCESS.md` maps each archive to its component. Run `sha256sum -c SOURCES-SHA256SUMS` beside the source files and `SOURCE_ACCESS.md` to verify them.

<details>
<summary>All @ASSET_COUNT@ files with size and SHA-256</summary>

| File | Bytes | SHA-256 |
|---|---:|---|
@RELEASE_FILES@

</details>

## Credits

NX2Phone is built on the work of the developers of Linux and LKL, LineageOS, the Android Open Source Project, F-Droid, Fennec F-Droid, OunceVK, Mesa, devkitPro, libounce, libnx, NX2PC, and many others. The ZIP includes their notices and license texts.

NX2Phone is an independent project. It is not affiliated with, endorsed by, or sponsored by Nintendo, Google, the LineageOS project, the Linux Foundation, Mozilla, F-Droid, or NVIDIA. Please report problems here, not to them. Android is a trademark of Google LLC. Linux® is the registered trademark of Linus Torvalds in the U.S. and other countries. Firefox® is a trademark of the Mozilla Foundation. Nintendo Switch, Mario Kart, and The Legend of Zelda are trademarks of Nintendo.

Maintained by **EreCore (Dean Schroeder)**.
