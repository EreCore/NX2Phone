#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The disk "phone": the disk "core" and Java on top of it, compiled for our runtime.
# Project maintainer: EreCore (Dean Schroeder)
#   tools/disk/phone_disk.sh [target folder, default build-package/phone]
# Needed before: tools/art/build.sh. Whether it may be passed on is checked by tools/release/publish.py.
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); P=${NX2P_PACKAGE:-$Q/external/package}; Z=${1:-$Q/build-package/phone}
A=$Q/build-art/out; J=$Q/build-package/java   # J: everything compiled, stays for the next time
list=$Q/tools/disk/selection/phone.txt
[ -x "$A/arm64/bin/dalvikvm64" ] || { echo "The Java runtime is missing, first tools/art/build.sh" >&2; exit 2; }
# It is compiled against the package with our changes (dexpatch.py, systemui_tile.py). The copy shares its space with the original.
N=$Q/build-package/package-java
if [ ! "$N/done" -nt "$Q/tools/disk/dexpatch.py" ] || \
   [ ! "$N/done" -nt "$Q/tools/disk/systemui_tile.py" ] || \
   [ ! "$N/done" -nt "$Q/tools/disk/netpatch.py" ] || \
   [ ! "$N/done" -nt "$Q/guest/systemui/SyncTile.java" ]; then
	rm -rf "$N"; mkdir -p "$N"; cp -a --reflink=auto "$P"/{apex,system,system_ext,product} "$N/"; rm "$N/system/framework/framework.jar"
	"$Q/tools/disk/dexpatch.py" "$P/system/framework/framework.jar" "$N/system/framework/framework.jar"
	# A mistake of Android that matters here: without Bluetooth "Sound & vibration" has no list of
	# output devices and crashes, again and again.
	patch() { local a=$1; shift; "$Q/tools/disk/dexpatch.py" --nothing "$P/$a" "$N/$a.new" "$@"; mv "$N/$a.new" "$N/$a"; }
	patch system_ext/priv-app/Settings/Settings.apk "Lcom/android/settings/sound/MediaOutputPreferenceController;.onStart" \
		"Lcom/android/settings/sound/MediaOutputPreferenceController;.onStop"
	# The system UI draws the bar with the three buttons, because the home screen goes when an app needs the memory.
	a=system_ext/priv-app/Launcher3QuickStep/Launcher3QuickStep.apk
	"$Q/tools/disk/dexpatch.py" --home "$P/$a" "$N/$a.new"; mv "$N/$a.new" "$N/$a"
	# At the start, two waits of five seconds for a lock screen, and a system UI that is started twice (dexpatch.py, SYSTEM)
	"$Q/tools/disk/dexpatch.py" --system "$P/system/framework/services.jar" "$N/system/framework/services.jar.new"
	mv "$N/system/framework/services.jar.new" "$N/system/framework/services.jar"
	# No virtual machines on the console: stops the endless thread that waits for virtualizationmaintenance once a second.
	patch apex/com.android.virt/javalib/service-virtualization.jar "Lcom/android/system/virtualmachine/VirtualizationSystemService;.onBootPhase"
	"$Q/tools/disk/systemui_tile.py" "$P/system_ext/priv-app/SystemUI/SystemUI.apk" "$N/system_ext/priv-app/SystemUI/SystemUI.apk.new"
	mv "$N/system_ext/priv-app/SystemUI/SystemUI.apk.new" "$N/system_ext/priv-app/SystemUI/SystemUI.apk"
	# The network service runs in the system server instead of as a program of its own with 270 MiB. Both parts, or it stays.
	for a in system/priv-app/NetworkStack/NetworkStack.apk $(cd "$P" && ls -d apex/com.android.tethering/priv-app/*/TetheringNext.apk); do
		"$Q/tools/disk/netpatch.py" "$P/$a" "$N/$a.new" "$P/system_ext/priv-app/SystemUI/SystemUI.apk"; mv "$N/$a.new" "$N/$a"
	done
	touch "$N/done"
fi
export NX2P_PACKAGE=$N
kp=$("$Q/tools/art/classpath.py" "$N" boot)
newer() { local d; for d in "${@:2}"; do [ "$1" -nt "$d" ] || return 1; done; }   # is the first one newer than all others?
fw_hash=$(sha256sum "$N/system/framework/framework.jar" | cut -d' ' -f1)
if [ ! -e "$A/phone/arm64/boot.oat" ] || [ "$fw_hash" != "$(cat "$A/phone/arm64/framework.sha256" 2>/dev/null || true)" ] || \
   ! newer "$A/phone/arm64/boot.oat" "$A/host/bin/dex2oat64" "$Q"/tools/art/{bootimage.sh,bootprofile.py}; then
	# Only the classes of Android's own profile go into the image. With all of them it has 64 MiB, and each program needs a copy.
	"$Q/tools/art/bootprofile.py" "$P/system/etc/boot-image.prof" {"$P","$N"}/system/framework/framework.jar "$Q/build-package/boot-image.prof"
	"$Q/tools/art/bootimage.sh" --out="$A/phone" --jobs=14 --class-path="$kp" --profile="$Q/build-package/boot-image.prof" > "$Q/build-package/image.log" 2>&1 || { tail -20 "$Q/build-package/image.log" >&2; exit 1; }
	printf '%s\n' "$fw_hash" > "$A/phone/arm64/framework.sha256"
fi
# each app of the list and of the modules is compiled
apps=$(cd "$P" && for m in $(grep -oE '^(file|module) .*' "$list" | sed 's/#.*//' | tr ' ' '\n' | grep -E '^/.*app/|^com\.'); do
	case $m in com.*) find "apex/$m" -name '*.apk' ;; *) find "${m#/}" -name '*.apk' 2>/dev/null || find "$(dirname "${m#/}")" -name '*.apk' ;; esac
done | sed 's|^|/|' | sort -u)
if [ ! -e "$J/done" ] || [ "$A/phone/arm64/boot.oat" -nt "$J/done" ] || [ "$list" -nt "$J/done" ] || [ "$N/done" -nt "$J/done" ]; then
	rm -rf "$J"; "$Q/tools/art/programs.sh" "$J" $apps > "$Q/build-package/programs.log" 2>&1 || { grep -A5 'NOT COMPILED' "$Q/build-package/programs.log" >&2; exit 1; }
	touch "$J/done"
fi
export TMPDIR=$Q/build-package/tmp; mkdir -p "$TMPDIR"   # /tmp lies in memory and is too small for it
u=$(mktemp -d); trap 'rm -rf "$u"' EXIT
cp -a "$J/." "$u/"; rm -f "$u/done"
cp -a "$Q/os/init/phone/." "$u/"
mkdir -p "$u/vendor/usr"; cp -a "$Q"/guest/input/{idc,keylayout} "$u/vendor/usr/"   # our keyboard, mouse and controller (gfx/input_phone.h)
mkdir -p "$u/apex/com.android.art/bin" "$u/apex/com.android.art/lib64" "$u/system/framework/arm64" "$u/product/etc"
cp "$A"/arm64/bin/{dalvikvm64,dex2oat64} "$u/apex/com.android.art/bin/"; cp "$A"/arm64/lib64/*.so "$u/apex/com.android.art/lib64/"
# The C library with our allocator (os/patches/scudo). It has to offer everything that the package's offers.
for c in apex/com.android.runtime/lib64/bionic system/lib64/bootstrap; do
	names() { readelf -W --dyn-syms "$1" | awk 'NF >= 8 && $7 != "UND" { print $4, $8 }' | sort -u; }
	missing=$(comm -13 <(names "$A/arm64/bionic/libc.so") <(names "$P/$c/libc.so"))
	[ -z "$missing" ] || { echo "Our libc.so lacks, compared with $c:" $missing >&2; exit 1; }
	mkdir -p "$u/$c"; cp "$A/arm64/bionic/libc.so" "$u/$c/"
done
cp "$A"/phone/arm64/boot.{art,oat,vdex} "$u/system/framework/arm64/"; cp "$N"/system/framework/{framework,services}.jar "$u/system/framework/"
# Settings without its mistake (above), SystemUI with the input tile, and the VM service switched off
mkdir -p "$u/system_ext/priv-app/Settings" "$u/system_ext/priv-app/SystemUI" "$u/apex/com.android.virt/javalib"
cp "$N/system_ext/priv-app/Settings/Settings.apk" "$u/system_ext/priv-app/Settings/"
cp "$N/system_ext/priv-app/SystemUI/SystemUI.apk" "$u/system_ext/priv-app/SystemUI/"
cp "$N/apex/com.android.virt/javalib/service-virtualization.jar" "$u/apex/com.android.virt/javalib/"
for a in system/priv-app/NetworkStack/NetworkStack.apk $(cd "$N" && ls -d apex/com.android.tethering/priv-app/*/TetheringNext.apk); do
	mkdir -p "$u/${a%/*}"; cp "$N/$a" "$u/$a"
done
# Values that a manufacturer sets for his device: at most eight programs in the background (each costs about
# 250 MiB here; before an app all of them go, stage/front.c, and with four Android ended the keyboard at the start already), no lock screen, set up without an assistant, and the screen stays on. The start does not wait
# until the wallpaper is drawn, and the keyboard on the screen comes only when there is something to write. Everything is dark (night mode 2: always).
# Android does not hold home screen and WebView as whole files once more (Pinner): on phones that protects them from
# being swapped out, which does not exist here, and it took about 100 MiB.
mkdir -p "$u/system/priv-app/SettingsProvider"
"$Q/tools/disk/valuepatch.py" "$P/system/framework/framework-res.apk" "$u/system/framework/framework-res.apk" \
	array/config_deviceSpecificSystemServices=nx2phone.device.ConsoleService integer/config_customizedMaxCachedProcesses=8 bool/config_disableLockscreenByDefault=true bool/config_checkWallpaperAtBoot=false \
	bool/config_preventImeStartupUnlessTextEditor=true integer/config_pinnerHomePinBytes=0 integer/config_pinnerWebviewPinBytes=0 integer/config_pinnerMaxPinnedMemoryPercentage=0 bool/config_useCurrentRotationOnRotationLockChange=true bool/config_allowAllRotations=true \
	integer/config_screenBrightnessSettingDefault=255 integer/config_defaultNightMode=2 integer/config_keyguardDrawnTimeoutOnBoot=1 \
	"string/config_icon_mask=M50,0 C10,0 0,10 0,50 C0,90 10,100 50,100 C90,100 100,90 100,50 C100,10 90,0 50,0 Z" \
	integer/config_navBarInteractionMode=0 bool/config_showNavigationBar=true   # Back, Home and Overview as buttons
"$Q/tools/disk/valuepatch.py" "$P/system/priv-app/SettingsProvider/SettingsProvider.apk" "$u/system/priv-app/SettingsProvider/SettingsProvider.apk" \
	bool/def_device_provisioned=true bool/def_user_setup_complete=true bool/def_lockscreen_disabled=true \
	integer/def_screen_off_timeout=1800000 integer/def_long_press_timeout_millis=1000 integer/def_screen_brightness=255 bool/def_stay_on_while_plugged_in=true
# What is there until the home screen can come, instead of Settings (FallbackHome)
"$Q/tools/disk/wait_app.sh" "$u/system_ext/app/NX2PhoneWait/NX2PhoneWait.apk"
"$Q/tools/disk/console.sh" "$u"
# Android's system properties in eight pieces of memory instead of 391
"$Q/tools/disk/properties.py" "$P" "$u"
# Of the modules only what Android reads from their files: name, signature and licenses
"$Q/tools/disk/module_shell.py" "$P" "$u"
# web pages in other apps
"$Q/tools/disk/webview.py" "$P/product/app/webview/webview.apk" "$u/product/app/webview"
# Our own icons for the apps, in the soft shape from above (config_icon_mask)
"$Q/tools/disk/app_icons.py" "$Q/build-art/tree/prebuilts/sdk/tools/linux/bin/aapt2" "$P/system/framework/framework-res.apk" "$u/system_ext/overlay"
# A piece to check the sound, computed by ourselves. The first start puts it into the user's music.
mkdir -p "$u/system_ext/media"; "$Q/tools/disk/test_tone.py" "$u/system_ext/media/NX2Phone Test Tone.wav"
# Apps that exist here instead of phone, messages and camera
l=system_ext/priv-app/Launcher3QuickStep; mkdir -p "$u/$l"
"$Q/tools/disk/launcher.py" "$Q/build-art/tree/prebuilts/sdk/tools/linux/bin/aapt2" "$N/$l/Launcher3QuickStep.apk" "$u/$l/Launcher3QuickStep.apk"
mkdir -p "$Z"; "$Q/tools/disk/animation.py" "$P/system/fonts/Roboto-Regular.ttf" "$Z/start.ani"   # the program plays it itself
# init reads this file last, so it wins against the package
cat "$P/product/etc/build.prop" "$Q/os/init/phone.prop" > "$u/product/etc/build.prop"
echo "ro.nx2.classes=$(sha256sum "$A/phone/arm64/boot.oat" | cut -c1-16)" >> "$u/product/etc/build.prop"   # nx2-compile.sh
# The id of the system. When it changes, Android reads all packages anew after an update, as on every phone.
# Otherwise it takes what it remembered in the data, and a changed description (netpatch.py) would never count.
f=$(sed -n 's/^ro.system_ext.build.fingerprint=//p' "$N/system_ext/etc/build.prop" | head -1)
[ -n "$f" ] || { echo "system_ext has no id (ro.system_ext.build.fingerprint)" >&2; exit 1; }
k=$(find "$u" -type f \( -name '*.apk' -o -name '*.jar' -o -name '*.prop' -o -name '*.xml' \) -print0 | sort -z | xargs -0 cat | sha256sum | cut -c1-12)
echo "ro.system_ext.build.fingerprint=$f:$k" >> "$u/product/etc/build.prop"
"$Q/tools/build/build.sh" sim nx2prepare > "$Q/build-package/nx2prepare.log" 2>&1 || { tail -20 "$Q/build-package/nx2prepare.log" >&2; exit 1; }
NX2P_PACKAGE=$P SELECTION=$list PREPARED=$Q/build-sim/rt/nx2prepare "$Q/tools/disk/core_disk.sh" "$Z" "$u"
# What the user has: /data as a disk of its own, empty. Written completely, so that nothing has to be done on the console.
truncate -s 1G "$Z/data.new"
mke2fs -q -F -t ext4 -b 4096 -m 0 -L data -E lazy_itable_init=0,lazy_journal_init=0,root_owner=1000:1000 "$Z/data.new"
rm -f "$Z/data.000"; mv "$Z/data.new" "$Z/data.000"
echo "$Z/data.000, 1024 MiB, in use: $(du -m "$Z/data.000" | cut -f1) MiB"
