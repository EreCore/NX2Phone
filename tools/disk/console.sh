#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the device-specific system service without another Java process, and what takes the place of Android's Wi-Fi.
# Project maintainer: EreCore (Dean Schroeder)
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)
P=${NX2P_PACKAGE:-$Q/external/package}
B=${NX2P_SOURCES:-$Q/external}/tools/build-tools
J=$Q/build-art/tree/prebuilts/jdk/jdk21/linux-x86/bin
sdk=$Q/build-art/tree/prebuilts/sdk/36/public/android.jar
Z=$1
a=$(mktemp -d)
trap 'rm -rf "$a"' EXIT
jar=/system/framework/nx2-device.jar
init=/system/etc/init/hw/init.rc
wifi=/apex/com.android.wifi/javalib/service-wifi.jar
mkdir -p "$Z/system/framework" "$Z/system/etc/init/hw" "$Z${wifi%/*}" "$a/dex" "$a/wifi"
"$J/javac" -source 17 -target 17 -proc:none -nowarn -cp "$sdk" -d "$a/k" "$Q"/guest/device/{api/,}*.java "$Q"/guest/wifi/*.java
"$J/java" -cp "$B/lib/d8.jar" com.android.tools.r8.D8 --release --min-api 35 --lib "$sdk" --classpath "$a/k" \
	--output "$a/dex" "$a"/k/nx2phone/device/*.class "$a/k/com/android/server/wm/RotationRefresh.class"
"$J/java" -cp "$B/lib/d8.jar" com.android.tools.r8.D8 --release --min-api 35 --lib "$sdk" --classpath "$a/k" \
	--output "$a/wifi" "$a"/k/com/android/server/wifi/*.class "$a"/k/com/android/server/wifi/scanner/*.class
# Keep all precompiled class loader contexts intact. derive_classpath places
# platform jars BEFORE APEX jars, so append the device jar to the finished list.
python3 -I - "$P$init" "$Z$init" "$jar" "$Z$jar" "$a/dex/classes.dex" "$Z$wifi" "$a/wifi/classes.dex" <<'PY2'
from pathlib import Path
import sys, zipfile
base, dest, jar, out, dex, wifi, wifi_dex = sys.argv[1:]
old = Path(base).read_text()
load = "    load_exports /data/system/environ/classpath"
if old.count(load) != 1:
    raise SystemExit("Missing classpath import")
append = '    exec u:r:init:s0 root root -- /system/bin/toybox sed -i "s|^export SYSTEMSERVERCLASSPATH .*|&:' + jar + '|" /data/system/environ/classpath'
Path(dest).write_text(old.replace(load, append + chr(10) + load))
for name, code in ((out, dex), (wifi, wifi_dex)):
    with zipfile.ZipFile(name, 'w') as z:
        z.write(code, 'classes.dex')
PY2
