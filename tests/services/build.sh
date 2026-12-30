#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Does an app find in the phone what every real device has? Builds the test app, installs and starts it and waits for
# its verdict. Only for testing, it goes into no package.
# Project maintainer: EreCore (Dean Schroeder)
#   NX2PHONE_IP=127.0.0.1 tests/services/build.sh
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); W=${NX2P_SOURCES:-$Q/external}/tools
J=$Q/build-art/tree/prebuilts/jdk/jdk21/linux-x86/bin; B=$W/build-tools; P=${NX2P_PACKAGE:-$Q/external/package}
D=$Q/tools/dev/nx2phone.py; a=$(mktemp -d); trap 'rm -rf "$a"' EXIT
classes=$(ls "$Q"/build-art/tree/prebuilts/sdk/3[56]*/public/android.jar | sort | tail -1)
"$B/aapt2" link -o "$a/empty.apk" -I "$P/system/framework/framework-res.apk" --manifest "$Q/tests/services/AndroidManifest.xml"
# the services that apps may use officially: from the SDK itself
{ echo 'package nx2phone.services; final class Names { static final String[] ALL = {'
  "$J/javap" -constants -cp "$classes" android.content.Context | grep -oE '_SERVICE = "[^"]+"' | grep -oE '"[^"]+"' | sort -u | sed 's/$/,/'
  echo '}; }'; } > "$a/Names.java"
"$J/javac" -nowarn -source 17 -target 17 -proc:none -cp "$classes" -d "$a/k" "$Q/tests/services/Services.java" "$a/Names.java" 2>&1 | grep -v 'warning\|Note' || true
"$J/java" -cp "$B/lib/d8.jar" com.android.tools.r8.D8 --release --min-api 35 --lib "$classes" --output "$a" $(find "$a/k" -name '*.class')
(cd "$a" && python3 -I -c "import zipfile; zipfile.ZipFile('empty.apk', 'a').write('classes.dex')")
"$Q/tools/disk/wait_app.sh" --sign "$a/empty.apk" "$a/services.apk"
"$D" install "$a/services.apk" | tail -1
"$D" sh 'am force-stop nx2phone.services; logcat -c; am start -n nx2phone.services/.Services' > /dev/null
"$D" sh -t 40 'for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do logcat -d -s NX2SERVICES:V | grep -q " questions, " && break; sleep 2; done; logcat -d -v raw -s NX2SERVICES:V' | grep -v '^---' | tee "$a/out"
grep -q ' questions, 0 failed' "$a/out"
