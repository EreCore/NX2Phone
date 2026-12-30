# Source code of NX2Phone @VERSION@

Maintained by **EreCore (Dean Schroeder)**, repository `EreCore/NX2Phone`, tag `v@VERSION@`.

The archives below belong to the same release as `NX2Phone-@VERSION@.zip`. Keep them together with `SOURCES-SHA256SUMS` and check them with `sha256sum -c SOURCES-SHA256SUMS`.

`NX2Phone.nro` has @NRO_BYTES@ bytes and the SHA-256 `@NRO_SHA@`. It was built from integration revision `@COMMIT@` (the program and system-disk source code in `NX2Phone-@VERSION@-source.tar.gz` at tag `v@VERSION@` are identical; later commits only updated documentation and release tooling).

## Archives of this release

| File | Bytes | SHA-256 | What it is |
|---|---:|---|---|
@SOURCES@

## The Android side

`NX2Phone-@VERSION@-lineageos-manifest.xml` is the complete list of the 1244 repositories that the official LineageOS package was built from, each with its exact revision. For a repository named `LineageOS/<name>` the source is at `https://github.com/LineageOS/<name>/tree/<revision>`, for one named `platform/<path>` at `https://android.googlesource.com/platform/<path>/+/<revision>`. What NX2Phone changes is in its own source tree, in `os/patches/` for the Java runtime and the C library, and in `tools/disk/` for everything else.

| Component | Repository | Revision |
|---|---|---|
@REVISIONS@

- **Android System WebView:** `LineageOS/android_external_chromium-webview_prebuilt_arm64` holds the file, `LineageOS/android_external_chromium-webview_patches` says which version of Chromium it is and what LineageOS changes. The source of Chromium is at <https://chromium.googlesource.com/chromium/src>.
- **F-Droid 2.0.3:** the corresponding source archive (`org.fdroid.fdroid_2000053_src.tar.gz`, GPL-3.0-or-later) is included directly in this release, from <https://f-droid.org/packages/org.fdroid.fdroid/>.
- **Fennec F-Droid 162.0.1:** f-droid.org publishes the MPL-2.0 source archive of each version beside the app under *Versions* at <https://f-droid.org/packages/org.mozilla.fennec_fdroid/>.

## Build

`BUILDING.md` in the source tree says how. The tools are devkitA64 GCC 15.2.0-7, libounce 20261127 and OunceVK 20261123.1 for the program, and the official LineageOS package named in `CHANGES.md` for the disk.

If something is missing or a checksum does not match, please open an issue at `EreCore/NX2Phone`. For three years after the last download of this version was offered, the maintainer also sends the source code of the GPL and LGPL parts on request, at no more than the cost of sending it.
