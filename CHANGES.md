# What NX2Phone changes in LineageOS

The system disk is made from the official package `lineage-24.0-20261223-nightly-tangorpro-signed.zip`. Every change is made by a script in the source code of NX2Phone, mostly in `tools/disk/` and `os/`. This list is there because the Apache License 2.0 and the GNU GPL ask for a notice of changes.

| What | Change |
|---|---|
| 87 files that belong to Google | left out. The list is `tools/disk/selection/proprietary.txt`, taken from LineageOS's own `proprietary-files.txt` for this device |
| Parts for hardware that the console does not have or keeps for itself | left out: camera, modem, Bluetooth, NFC, Wi-Fi driver, updater, setup wizard, virtual machines (`tools/disk/selection/phone.txt`) |
| Module packages (`/system/apex`) | reduced to name, signature and licenses. What was in them lies unpacked under `/apex` |
| Java runtime (ART) | built from source with the patches in `os/patches/`: no just-in-time compiler, memory from our runtime |
| Framework, system server, SystemUI, Settings, launcher, SettingsProvider, NetworkStack, Tethering | single methods and default values changed (`dexpatch.py`, `systemui_tile.py`, `netpatch.py`, `valuepatch.py`, `launcher.py`) and compiled again |
| Device services | our own instead of the tablet's: graphics, sound, sensors, power, Wi-Fi state, apex information (`guest/`) |
| Identity | the phone calls itself *NX2Phone*, unofficial build. The package calls itself *Pixel Tablet* |
| Start animation | our own, drawn by `tools/disk/animation.py` and played by the program itself |

F-Droid and Fennec are not changed. They are the files that f-droid.org publishes, with its signature.
