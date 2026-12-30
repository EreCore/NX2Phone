#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Compiles guest/start/wait, the page that is there until the home screen can come.
# Project maintainer: EreCore (Dean Schroeder)
#   wait_app.sh <target.apk>
# It is signed with a key that exists only on this PC (build-package/apps.p12): the system takes
# every app that lies on the disk, it only has to have some signature.
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); W=${NX2P_SOURCES:-$Q/external}/tools
J=$Q/build-art/tree/prebuilts/jdk/jdk21/linux-x86/bin; B=$W/build-tools; P=${NX2P_PACKAGE:-$Q/external/package}
if [ "${1:-}" = --sign ]; then only=$(realpath "$2"); shift 2; fi   # only sign: app_icons.py
target=$(realpath -m "$1"); s=$Q/build-package/apps.p12; a=$(mktemp -d); trap 'rm -rf "$a"' EXIT
[ -f "$s" ] || "$J/keytool" -genkeypair -keystore "$s" -storetype PKCS12 -storepass nx2phone -alias apps -keyalg EC -groupname secp256r1 -validity 10000 -dname "CN=NX2Phone" 2> /dev/null
if [ -n "${only:-}" ]; then
	"$B/zipalign" -f 4 "$only" "$a/aligned.apk"; mkdir -p "$(dirname "$target")"
	"$J/java" -jar "$B/lib/apksigner.jar" sign --ks "$s" --ks-pass pass:nx2phone --min-sdk-version 35 --v4-signing-enabled false --out "$target" "$a/aligned.apk"
	exit
fi
r=$P/system/framework/framework-res.apk
classes=$(ls "$Q"/build-art/tree/prebuilts/sdk/3[56]*/public/android.jar 2>/dev/null | sort | tail -1)
[ -f "$classes" ] || { echo "Android's classes are missing (prebuilts/sdk/*/public/android.jar)" >&2; exit 2; }
"$B/aapt2" link -o "$a/empty.apk" -I "$r" --manifest "$Q/guest/start/wait/AndroidManifest.xml"
"$J/javac" -nowarn -source 17 -target 17 -proc:none -cp "$classes" -d "$a/k" "$Q"/guest/start/wait/*.java 2>&1 | grep -v 'warning\|Note' || true
"$J/java" -cp "$B/lib/d8.jar" com.android.tools.r8.D8 --release --min-api 35 --lib "$classes" --output "$a" "$a"/k/nx2phone/wait/*.class
(cd "$a" && python3 -I -c "import zipfile; zipfile.ZipFile('empty.apk', 'a').write('classes.dex')")
"$B/zipalign" -f 4 "$a/empty.apk" "$a/aligned.apk"
mkdir -p "$(dirname "$target")"
"$J/java" -jar "$B/lib/apksigner.jar" sign --ks "$s" --ks-pass pass:nx2phone --min-sdk-version 35 --v4-signing-enabled false --out "$target" "$a/aligned.apk"
"$J/java" -jar "$B/lib/apksigner.jar" verify --min-sdk-version 35 "$target"
echo "Wait page: $(stat -c %s "$target") bytes"
