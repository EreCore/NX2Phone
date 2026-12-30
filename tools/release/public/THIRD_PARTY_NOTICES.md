# Third-party notices and licensing

**Project maintainer: EreCore (Dean Schroeder)**

NX2Phone's own source files are licensed under the **GNU GPL, version 2 or later**, unless a file says otherwise in its SPDX header. `NX2Phone.nro` contains the Linux kernel (GPL-2.0-only) as a library, so the program as a whole is distributed under the **GNU GPL, version 2** (`LICENSE`).

The system disk, F-Droid and Fennec are separate works that lie beside the program. Each keeps its own license. Paths such as `licenses/...` and `apps/...` below refer to `switch/NX2Phone/` inside the binary release ZIP (in the source repository, the static license texts live under `tools/release/public/licenses/`).

## 1. What is inside `NX2Phone.nro`

| Component | Version | License |
|---|---|---|
| NX2Phone, with the host, runtime, graphics and diagnostics code taken over from [NX2PC](https://github.com/EreCore/NX2PC) 0.5.5 | @VERSION@ | GPL-2.0-or-later (`LICENSE`) |
| Network address translation, `kernel/net/nat.c`, adapted from the homebrew project Firefox Ounce | – | GPL-2.0-only |
| Linux Kernel Library (`lkl/linux`, commit `642b93a78e92`) brought to Linux 6.18.71, with the patches in `kernel/patches/` | 6.18.71 | GPL-2.0-only with the syscall note (`licenses/LICENSE-GPL-2.0.txt`) |
| Console font `LatGrkCyr-12x22` from kbd | 2.10.0 | GPL-2.0 |
| OunceVK: OpenGL ES over Vulkan for Switch 2, built on Mesa 26.2.2, with zlib 1.3.1 | 20261123.1 | MIT, Khronos, zlib (`licenses/ouncevk-20261123.1/`) |
| libounce, the Switch 2 version of libnx, with mimalloc | 20261127 | ISC, MIT (`licenses/libnx-ISC.txt`, `licenses/libounce-ISC.txt`, `licenses/libounce-additional-notices.txt`, `licenses/mimalloc-MIT.txt`) |
| newlib of devkitA64 | 4.6.0.20260123-4 | BSD and similar (`licenses/newlib-COPYING.NEWLIB.txt`, `licenses/Runtime-supplement.txt`) |
| GCC runtime of devkitA64 (libgcc, libstdc++) | 15.2.0-7 | GPL-3.0-or-later with the GCC Runtime Library Exception 3.1 (`licenses/GPL-3.0.txt`, `licenses/GCC-Runtime-Library-Exception.txt`) |

## 2. The system disk (`disk/root.*`, `start.pak`, `apps.pak`, `data.000`)

An **unofficial, modified build of LineageOS 24.0** (Android 17, `android-17.0.0_r1`), made from the official package of 23 December 2026. `CHANGES.md` lists the changes.

- **Android Open Source Project and LineageOS:** mostly Apache License 2.0 (`licenses/Apache-2.0.txt`), and many smaller components under BSD, MIT, ISC, SIL OFL, Unicode and other licenses. Their complete notices, file by file, are in `licenses/android/`: `system.xml`, `system_ext.xml` and `product.xml` for the partitions, and one file for each module. They are the ones that the LineageOS build made. On the phone they are at *Settings > About > Legal information*.
- **No proprietary files:** the 87 files of the official package that LineageOS lists as taken from Google's factory image (`tools/disk/selection/proprietary.txt`) are not included.
- **Copyleft components on the disk.** Exact revisions and the places of their source code are in `SOURCE_ACCESS.md`.

| Component | Files | License |
|---|---|---|
| e2fsprogs 1.47.2 | `e2fsck`, `libext2*` | GPL-2.0 (`e2fsck`), LGPL-2.0 (`libext2fs`, `libext2_e2p`), BSD and MIT (others) |
| iptables 1.8.11 | `iptables` and its other names | GPL-2.0-or-later |
| iproute2 | `ip`, `tc`, `libiprouteutil`, `libnetlink` | GPL-2.0-or-later |
| libnl | `libnl.so` | LGPL-2.1-only |
| libcap | `libcap.so` | BSD-3-Clause, chosen from BSD-3-Clause or GPL-2.0 |
| fec | `libfec_rs.so` | LGPL-2.1 |
| OpenJDK code in Android's core library and Java runtime | `core-oj.jar`, `libopenjdk*.so`, and what is compiled from them (`boot.*`) | GPL-2.0 with the Classpath Exception (`licenses/android/com.android.art.html`) |
| ethtool, libmnl | `ethtool` in `com.android.tethering` | GPL-2.0, LGPL-2.1-or-later |
| libelf from elfutils | inside of the programs that load network filters | LGPL-3.0-or-later or GPL-2.0-or-later |
| Etar, the calendar | `Etar.apk` | GPL-3.0 (`licenses/GPL-3.0.txt`) |
| Twelve, the music player | `Twelve.apk` | Apache-2.0, parts under CC-BY-SA-4.0 (`licenses/CC-BY-SA-4.0.txt`), as its repository `LineageOS/android_packages_apps_Twelve` says |
| Hyphenation patterns for Hungarian, Russian and Swedish | `hyph-hu`, `hyph-ru`, `hyph-sv` | MPL 1.1 / GPL-2.0 / LGPL-2.1, LGPL-2.1, LGPL and MPL. The texts are on the disk beside them, `/system/usr/hyphen-data/*.lic.txt` |
| FreeType | `libft2.so` | FreeType License, chosen from FTL or GPL-2.0 |
| Android System WebView (Chromium) | `webview.apk`, `libwebviewchromium.so` | BSD-3-Clause, with parts under LGPL-2.1 (Blink, FFmpeg), MPL and others. The full list is in the app: `assets/webview_licenses.notice` |

- **Fraunhofer FDK AAC** (`libFraunhoferAAC.so`): redistributed with the complete license text (`licenses/FDK-AAC.txt`) and without a fee; its corresponding source archive (`lineageos-aac.tar.gz`) is included in this release (`SOURCE_ACCESS.md`). The license grants no patent licenses.
- **Fonts:** Noto and Roboto families, SIL Open Font License 1.1 and Apache License 2.0; the notices are in `licenses/android/system.xml`.

## 3. Apps

| App | License | Source |
|---|---|---|
| F-Droid 2.0.3 (`apps/F-Droid.apk`) | GPL-3.0-or-later (`licenses/GPL-3.0.txt`) | `org.fdroid.fdroid_2000053_src.tar.gz` in this release (`SOURCE_ACCESS.md`); upstream <https://gitlab.com/fdroid/fdroidclient> |
| Fennec F-Droid 162.0.1 (`apps/Fennec.apk`) | MPL-2.0 (`licenses/MPL-2.0.txt`) and others, see *Settings > About > Libraries that we use* in the app | <https://f-droid.org/packages/org.mozilla.fennec_fdroid/> |

Both are the unchanged files of f-droid.org, with its signature. No add-ons are installed. Fennec is not a product of Mozilla and carries neither its name nor its logo.

## 4. Pictures

- The icon of NX2Phone shows a modified **Android robot**. The Android robot is reproduced or modified from work created and shared by Google and used according to terms described in the [Creative Commons 3.0 Attribution License](https://creativecommons.org/licenses/by/3.0/).
- The start animation is our own, drawn by `tools/disk/animation.py` using the Roboto font (Apache License 2.0) and played by the program itself.

## 5. Trademarks and independence

NX2Phone is an independent project. It is not affiliated with, endorsed by, sponsored by, or connected to Nintendo Co., Ltd., Google LLC, the LineageOS project, the Linux Foundation, the Mozilla Foundation, F-Droid, or NVIDIA. Android is a trademark of Google LLC. Linux® is the registered trademark of Linus Torvalds in the U.S. and other countries. Firefox is a trademark of the Mozilla Foundation. Nintendo Switch and Mario Kart are trademarks of Nintendo. All names are used only to say what is meant.
