#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Compiles system_server's JARs and the chosen apps on the PC, against the boot image of all modules:
# there is no JIT, and what is not compiled here runs in the interpreter.
# Project maintainer: EreCore (Dean Schroeder)
#   programs.sh <target folder, looks like the root of the device> [app in the package, for example /system/priv-app/X/X.apk]...
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); P=${NX2P_PACKAGE:-$Q/external/package}; OUT=$Q/build-art/out; BOOT=$OUT/phone
Z=$1; shift; mkdir -p "$Z"; Z=$(cd "$Z" && pwd)
path() { "$Q/tools/art/classpath.py" "$P" "$1"; }
BCP=$(path boot); SSCP=$(path systemserver); ONE_ONLY=$(path single)
host() { local l=${1//:\//:$P/}; echo "${l:+$P$l}"; }     # the same list with the paths on the PC
LOGS=$(mktemp -d); trap 'rm -rf "$LOGS"' EXIT

# where ART looks for the compiled version: beside the file, for modules in /system/framework/oat
odex() {
	case $1 in
	/apex/*) n=${1#/}; echo "/system/framework/oat/arm64/${n//\//@}@classes.odex" ;;
	*) echo "$(dirname "$1")/oat/arm64/$(basename "${1%.*}").odex" ;;
	esac
}

# <file> <environment on the PC> <environment on the device>
one() {
	unzip -Z1 "$P$1" 2>/dev/null | grep -x 'classes.dex' > /dev/null || { echo "no program, only pictures and texts: $1"; return 0; }
	local o; o=$Z$(odex "$1"); mkdir -p "$(dirname "$o")"
	if ! "$OUT/host/bin/dex2oat64" -j"${PER:-6}" --instruction-set=arm64 --instruction-set-variant="${VARIANT:-cortex-a76}" \
		--instruction-set-features=default --compiler-filter="${FILTER:-speed}" --inline-max-code-units="${INLINE:-8}" --explicit-fault-checks \
		--boot-image="$BOOT/boot.art" --android-root="$P/system" --dex-file="$P$1" --dex-location="$1" \
		--class-loader-context="$2" --stored-class-loader-context="$3" \
		--oat-file="$o" --output-vdex="${o%.odex}.vdex" --no-generate-debug-info --avoid-storing-invocation \
		--runtime-arg -Xms64m --runtime-arg -Xmx1024m --runtime-arg -Xgc:CMS --runtime-arg -Xno-sig-chain \
		--runtime-arg "-Xbootclasspath:$(host "$BCP")" --runtime-arg "-Xbootclasspath-locations:$BCP" > "$LOGS/$(basename "$1").txt" 2>&1; then
		echo "NOT COMPILED: $1"; grep -vE '^\s*$' "$LOGS/$(basename "$1").txt" | grep -oE "(error|Error was): .*|F dex2oat.*" | head -3 | cut -c1-900; rm -f "$o" "${o%.odex}.vdex"; return 1
	fi
	printf '%6d KiB  %s\n' $(($(stat -c %s "$o") >> 10)) "$1"
}

errors=0; n=0
launch() { one "$@" & n=$((n + 1)); if [ $n -ge "${PARALLEL:-4}" ]; then wait -n || errors=1; n=$((n - 1)); fi; }
before=""; for j in ${SSCP//:/ }; do launch "$j" "PCL[$(host "$before")]" "PCL[$before]"; before=${before:+$before:}$j; done
for j in ${ONE_ONLY//:/ }; do launch "$j" "PCL[];PCL[$(host "$SSCP")]" "PCL[];PCL[$SSCP]"; done
for a in "$@"; do launch "$a" "PCL[]" "PCL[]"; done
while [ $n -gt 0 ]; do wait -n || errors=1; n=$((n - 1)); done
exit $errors
