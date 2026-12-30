#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Compile the 14-JAR primary boot image on the host for NX2Phone's patched ART runtime.
# Project maintainer: EreCore (Dean Schroeder)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

PKG="${NX2P_PACKAGE:-${REPO_ROOT}/external/package}"
ART_OUT="${REPO_ROOT}/build-art/out"
OUT="${ART_OUT}/boot"
DEX2OAT="${ART_OUT}/host/bin/dex2oat64"
OATDUMP="${ART_OUT}/host/bin/oatdump"
JOBS="${JOBS:-12}"
FILTER="${FILTER:-speed}"
INLINE="${INLINE:-8}"   # as in programs.sh and os/init/phone.prop, the reason is there
VARIANT="${VARIANT:-cortex-a76}"

usage() {
	cat <<'EOF'
Usage: bootimage.sh [options]

Compiles the 14 primary bootclasspath JARs from external/package into a single-image
shared-boot-oat ARM64 boot image (boot.art, boot.oat, boot.vdex) with explicit
fault checks and without read barriers.

Options:
  --pkg=DIR        Path to unpacked LineageOS package (default: <repo>/external/package)
  --art=DIR        ART build output dir containing host/bin/dex2oat64 (default: <repo>/build-art/out)
  --out=DIR        Boot image output directory (default: <art>/boot)
  --jobs=N         dex2oat worker threads, capped at 14 (default: 12)
  --filter=NAME    Compiler filter (default: speed)
  --class-path=L   JARs, separated by colons (default: the 14 of DEX2OATBOOTCLASSPATH; all: classpath.py)
  --profile=FILE   ART profile: only the classes in it go into boot.art (default: all classes)
  --variant=NAME   ARM64 CPU variant (default: cortex-a76; matches AT_HWCAP=0x1197fb)
  -h, --help       Show this help message
EOF
}

PROFILE_ARGS=()
for arg in "$@"; do
	case "${arg}" in
		--pkg=*)
			PKG="${arg#*=}"
			;;
		--art=*)
			ART_OUT="${arg#*=}"
			DEX2OAT="${ART_OUT}/host/bin/dex2oat64"
			OATDUMP="${ART_OUT}/host/bin/oatdump"
			OUT="${ART_OUT}/boot"
			;;
		--out=*)
			OUT="${arg#*=}"
			;;
		--jobs=*)
			JOBS="${arg#*=}"
			;;
		--filter=*)
			FILTER="${arg#*=}"
			;;
		--class-path=*)
			CLASS_PATH="${arg#*=}"
			;;
		--profile=*)
			PROFILE_ARGS+=(--profile-file="${arg#*=}")
			;;
		--variant=*)
			VARIANT="${arg#*=}"
			;;
		-h|--help)
			usage
			exit 0
			;;
		*)
			echo "ERROR: unknown option: ${arg}" >&2
			usage >&2
			exit 2
			;;
	esac
done

if (( JOBS > 14 )); then
	JOBS=14
fi

if [[ ! -x "${DEX2OAT}" ]]; then
	echo "ERROR: host dex2oat64 not found: ${DEX2OAT} (run tools/art/build.sh first)" >&2
	exit 1
fi

BCP_JARS=(
	/apex/com.android.art/javalib/core-oj.jar
	/apex/com.android.art/javalib/core-libart.jar
	/apex/com.android.art/javalib/okhttp.jar
	/apex/com.android.art/javalib/bouncycastle.jar
	/apex/com.android.art/javalib/apache-xml.jar
	/system/framework/framework.jar
	/system/framework/framework-graphics.jar
	/system/framework/framework-location.jar
	/system/framework/ext.jar
	/system/framework/telephony-common.jar
	/system/framework/voip-common.jar
	/system/framework/ims-common.jar
	/system/framework/framework-ondeviceintelligence-platform.jar
	/apex/com.android.i18n/javalib/core-icu4j.jar
)

[[ -z "${CLASS_PATH:-}" ]] || IFS=: read -r -a BCP_JARS <<< "${CLASS_PATH}"

DEX_ARGS=()
for j in "${BCP_JARS[@]}"; do
	if [[ ! -f "${PKG}${j}" ]]; then
		echo "ERROR: missing bootclasspath jar: ${PKG}${j}" >&2
		exit 1
	fi
	DEX_ARGS+=(--dex-file="${PKG}${j}" --dex-location="${j}")
done

mkdir -p "${OUT}/arm64"
rm -f "${OUT}/arm64"/boot.* "${OUT}"/boot.vdex

echo "Compiling ${#BCP_JARS[@]}-JAR ARM64 boot image (filter=${FILTER}, variant=${VARIANT}, -j${JOBS}) ..."
t0="$(date +%s)"
"${DEX2OAT}" \
	-j"${JOBS}" \
	--instruction-set=arm64 \
	--instruction-set-variant="${VARIANT}" \
	--instruction-set-features=default \
	--compiler-filter="${FILTER}" --inline-max-code-units="${INLINE}" \
	--explicit-fault-checks \
	--shared-boot-oat \
	--single-image \
	--force-allow-oj-inlines \
	--base=0x70000000 \
	--image-format=uncompressed \
	--image="${OUT}/arm64/boot.art" \
	--oat-file="${OUT}/arm64/boot.oat" \
	--output-vdex="${OUT}/arm64/boot.vdex" \
	--android-root="${PKG}/system" \
	--no-generate-debug-info \
	--avoid-storing-invocation \
	"${PROFILE_ARGS[@]}" \
	--runtime-arg -Xms64m \
	--runtime-arg -Xmx1024m \
	--runtime-arg -Xgc:CMS \
	--runtime-arg -Xno-sig-chain \
	"${DEX_ARGS[@]}"
t1="$(date +%s)"

echo "Boot image compiled in $((t1 - t0))s:"
ls -lh "${OUT}/arm64"/boot.*

if [[ -x "${OATDUMP}" ]]; then
	echo "OatHeader summary:"
	"${OATDUMP}" --header-only --oat-file="${OUT}/arm64/boot.oat" | grep -E \
		'^(MAGIC:|VERSION:|INSTRUCTION SET:|INSTRUCTION SET FEATURES:|CONCURRENT COPYING:|explicit-fault-checks|shared-boot-oat|compiler-filter|concurrent-copying|bootclasspath|SIZE:)' \
		|| true
fi
