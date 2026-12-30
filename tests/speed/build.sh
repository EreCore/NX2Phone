#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# How fast is compiled app code? Builds the app that measures, installs it in the running phone, compiles it with each of the
# settings and says the times in ms, for each task the best of six tries. It goes into no package.
# Project maintainer: EreCore (Dean Schroeder)
#   NX2PHONE_IP=... tests/speed/build.sh ["" "--inline-max-code-units=8" ...]      default: as the phone compiles
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); W=${NX2P_SOURCES:-$Q/external}/tools
J=$Q/build-art/tree/prebuilts/jdk/jdk21/linux-x86/bin; B=$W/build-tools; P=${NX2P_PACKAGE:-$Q/external/package}
D=$Q/tools/dev/nx2phone.py; a=$(mktemp -d); trap 'rm -rf "$a"' EXIT
classes=$(ls "$Q"/build-art/tree/prebuilts/sdk/3[56]*/public/android.jar | sort | tail -1)
"$B/aapt2" link -o "$a/empty.apk" -I "$P/system/framework/framework-res.apk" --manifest "$Q/tests/speed/AndroidManifest.xml"
"$J/javac" -nowarn -source 17 -target 17 -proc:none -cp "$classes" -d "$a/k" "$Q/tests/speed/Speed.java" 2>&1 | grep -v 'warning\|Note' || true
"$J/java" -cp "$B/lib/d8.jar" com.android.tools.r8.D8 --release --min-api 35 --lib "$classes" --output "$a" $(find "$a/k" -name '*.class')
(cd "$a" && python3 -I -c "import zipfile; zipfile.ZipFile('empty.apk', 'a').write('classes.dex')")
"$Q/tools/disk/wait_app.sh" --sign "$a/empty.apk" "$a/speed.apk"
"$D" install "$a/speed.apk" | tail -1
before=$("$D" sh 'getprop dalvik.vm.dex2oat-flags' | head -1)
[ $# -gt 0 ] || set -- "$before"
for f in "$@"; do
	"$D" sh -t 40 "setprop dalvik.vm.dex2oat-flags '$f'; cmd package compile -m speed -f nx2phone.speed; setprop dalvik.vm.dex2oat-flags '$before'" > /dev/null
	"$D" sh 'am force-stop nx2phone.speed; logcat -c; am start -n nx2phone.speed/.Speed' > /dev/null
	"$D" sh -t 40 'for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17; do logcat -d -s NX2SPEED:V | grep -q " done" && break; sleep 2; done; logcat -d -v raw -s NX2SPEED:V' |
		grep '^done' | sed "s|^done|${f:-as_on_the_phone}|" || echo "$f: no answer"
done
"$D" sh 'pm uninstall nx2phone.speed' > /dev/null
