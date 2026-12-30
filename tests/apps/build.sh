#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Small apps of our own to check the folder "apps" (stage/apps.c): a single one, one of two parts, one with only
# 32-bit code, and a broken one. Project maintainer: EreCore (Dean Schroeder)
#   build.sh <target folder>
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); W=${NX2P_SOURCES:-$Q/external}/tools
J=$Q/build-art/tree/prebuilts/jdk/jdk21/linux-x86/bin; B=$W/build-tools; P=${NX2P_PACKAGE:-$Q/external/package}
N=$W/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin
target=$(realpath -m "$1"); a=$(mktemp -d); trap 'rm -rf "$a"' EXIT
classes=$(ls "$Q"/build-art/tree/prebuilts/sdk/3[56]*/public/android.jar | sort | tail -1)
mkdir -p "$a/src" "$a/lib/arm64-v8a" "$a/lib32/lib/armeabi-v7a" "$target/Two Parts"
cat > "$a/src/Main.java" <<'J'
package nx2phone.PACKAGE;
public final class Main extends android.app.Activity {
    static native int answer();
    @Override protected void onCreate(android.os.Bundle b) {
        super.onCreate(b);
        System.loadLibrary("probe");
        final android.widget.TextView t = new android.widget.TextView(this);
        t.setText("Our own code says " + answer());
        t.setTextSize(40);
        t.setGravity(android.view.Gravity.CENTER);
        setContentView(t);
        android.util.Log.i("nx2probe", getPackageName() + " runs, its own code says " + answer());
    }
}
J
manifest() { # package name extra-attributes contents
	echo "<manifest xmlns:android=\"http://schemas.android.com/apk/res/android\" package=\"nx2phone.$1\" android:versionCode=\"1\" android:versionName=\"1\" $3><uses-sdk android:minSdkVersion=\"26\" android:targetSdkVersion=\"34\"/>$4</manifest>"; }
app() { echo "<application android:label=\"$1\" android:hasCode=\"true\" android:extractNativeLibs=\"${2:-false}\"><activity android:name=\".Main\" android:exported=\"true\"><intent-filter><action android:name=\"android.intent.action.MAIN\"/><category android:name=\"android.intent.category.LAUNCHER\"/></intent-filter></activity></application>"; }
pack() { # target file, manifest, folder with the contents
	echo "$2" > "$a/AndroidManifest.xml"
	"$B/aapt2" link -o "$a/raw.apk" -I "$P/system/framework/framework-res.apk" --manifest "$a/AndroidManifest.xml"
	(cd "$3" && python3 -I - "$a/raw.apk" <<'Z'
import os, sys, zipfile
z = zipfile.ZipFile(sys.argv[1], "a")
for o, _, d in os.walk("."):
	for f in d:
		z.write(os.path.join(o, f), os.path.relpath(os.path.join(o, f), "."))
Z
	)
	"$B/zipalign" -f -P 16 4 "$a/raw.apk" "$a/aligned.apk"
	"$J/java" -jar "$B/lib/apksigner.jar" sign --ks "$Q/build-package/apps.p12" --ks-pass pass:nx2phone --min-sdk-version 26 --v4-signing-enabled false --out "$1" "$a/aligned.apk"; }
for p in one two three; do
	mkdir -p "$a/$p/code" "$a/$p/native/lib/arm64-v8a" "$a/$p/java"
	sed "s/PACKAGE/$p/" "$a/src/Main.java" > "$a/$p/java/Main.java"
	"$J/javac" -nowarn -source 17 -target 17 -proc:none -cp "$classes" -d "$a/$p/k" "$a/$p/java/Main.java" 2>&1 | grep -v 'warning\|Note' || true
	"$J/java" -cp "$B/lib/d8.jar" com.android.tools.r8.D8 --release --min-api 26 --lib "$classes" --output "$a/$p/code" "$a/$p"/k/nx2phone/$p/*.class
	echo "int Java_nx2phone_${p}_Main_answer(void *e, void *c) { (void)e; (void)c; return 42; }" > "$a/$p/probe.c"
	"$(ls "$N"/aarch64-linux-android3[45]-clang | tail -1)" -shared -fPIC -O2 -Wl,-z,max-page-size=16384 -o "$a/$p/native/lib/arm64-v8a/libprobe.so" "$a/$p/probe.c"
done
mkdir -p "$a/whole"; cp -r "$a/one/code/." "$a/one/native/." "$a/whole/"
pack "$target/Single.apk" "$(manifest one Single "" "$(app Single true)")" "$a/whole"
pack "$target/Two Parts/base.apk" "$(manifest two Split "" "$(app 'Two Parts')")" "$a/two/code"
pack "$target/Two Parts/split_config.arm64_v8a.apk" "$(manifest two Split 'split="config.arm64_v8a"' '<application android:hasCode="false"/>')" "$a/two/native"
cp -r "$a/three/code/." "$a/lib32/"; cp "$a/three/native/lib/arm64-v8a/libprobe.so" "$a/lib32/lib/armeabi-v7a/"
pack "$target/Only 32 Bit.apk" "$(manifest three Old "" "$(app Old)")" "$a/lib32"
head -c 5000 /dev/urandom > "$target/Broken.apk"
echo "Test apps: $(find "$target" -name '*.apk' | wc -l) files"
