#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds the test app for web pages inside of apps. Only for testing, it goes into no package.
# Project maintainer: EreCore (Dean Schroeder)
#   tests/webview/build.sh <target.apk> [number]   then: nx2phone.py install <target.apk>
# With a number the app is called nx2phone.webtest<number>: for several side by side.
#   nx2phone.py sh 'am start -n nx2phone.webtest/.Webtest -d https://example.org'; nx2phone.py log -g NX2WEB
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); W=${NX2P_SOURCES:-$Q/external}/tools
J=$Q/build-art/tree/prebuilts/jdk/jdk21/linux-x86/bin; B=$W/build-tools; P=${NX2P_PACKAGE:-$Q/external/package}
target=$(realpath -m "$1"); a=$(mktemp -d); trap 'rm -rf "$a"' EXIT
classes=$(ls "$Q"/build-art/tree/prebuilts/sdk/3[56]*/public/android.jar | sort | tail -1)
sed "s/package=\"nx2phone.webtest\"/package=\"nx2phone.webtest${2:-}\"/; s/\"\.Webtest\"/\"nx2phone.webtest.Webtest\"/; s/NX2 Webtest/NX2 Webtest ${2:-}/" "$Q/tests/webview/AndroidManifest.xml" > "$a/AndroidManifest.xml"
"$B/aapt2" link -o "$a/empty.apk" -I "$P/system/framework/framework-res.apk" --manifest "$a/AndroidManifest.xml"
"$J/javac" -nowarn -source 17 -target 17 -proc:none -cp "$classes" -d "$a/k" "$Q/tests/webview/Webtest.java" 2>&1 | grep -v 'warning\|Note' || true
"$J/java" -cp "$B/lib/d8.jar" com.android.tools.r8.D8 --release --min-api 35 --lib "$classes" --output "$a" $(find "$a/k" -name '*.class')
(cd "$a" && python3 -I -c "import zipfile; zipfile.ZipFile('empty.apk', 'a').write('classes.dex')")
"$Q/tools/disk/wait_app.sh" --sign "$a/empty.apk" "$target"
