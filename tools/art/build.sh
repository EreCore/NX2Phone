#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build NX2Phone ART runtime, ARM64 tools, and host dex2oat64/oatdump into build-art/out/.
# Project maintainer: EreCore (Dean Schroeder)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

TREE="${REPO_ROOT}/build-art/tree"
OUT="${REPO_ROOT}/build-art/out"
JOBS="${JOBS:-12}"
FETCH_JOBS="${FETCH_JOBS:-6}"
SKIP_FETCH="0"
SKIP_BOOT_IMAGE="0"

usage() {
	cat <<'EOF'
Usage: build.sh [options]

Prepares the minimal ART tree (via os/art/partial_tree.sh), builds host dex2oat64/oatdump
and target ARM64 libart/dalvikvm64/dex2oat64 + companion libraries with NX2Phone's
5 ART patches, copies outputs to build-art/out/, and compiles the 14-JAR ARM64
boot image into build-art/out/boot/.

Options:
  --tree=DIR        ART minimal checkout directory (default: <repo>/build-art/tree)
  --out=DIR         Output directory (default: <repo>/build-art/out)
  --jobs=N          Parallel Ninja/dex2oat jobs, capped at 14 (default: 12)
  --skip-fetch      Skip os/art/partial_tree.sh (assume --tree is already prepared)
  --no-boot-image   Skip compiling the 14-JAR boot image via bootimage.sh
  -h, --help        Show this help message
EOF
}

for arg in "$@"; do
	case "${arg}" in
		--tree=*)
			TREE="${arg#*=}"
			;;
		--out=*)
			OUT="${arg#*=}"
			;;
		--jobs=*)
			JOBS="${arg#*=}"
			;;
		--skip-fetch)
			SKIP_FETCH="1"
			;;
		--no-boot-image)
			SKIP_BOOT_IMAGE="1"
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

# Respect the machine concurrency limit (max 14 jobs).
if (( JOBS > 14 )); then
	echo "Capping parallel jobs from ${JOBS} to 14."
	JOBS=14
fi

if [[ "${SKIP_FETCH}" != "1" ]]; then
	"${REPO_ROOT}/os/art/partial_tree.sh" --dest="${TREE}" --jobs="${FETCH_JOBS}"
fi

INTER="${TREE}/out/soong/.intermediates/art"
LIBC="out/soong/.intermediates/bionic/libc/libc/android_arm64_armv8-a_shared_apex10000/libc.so"
TARGETS=(
	"out/host/linux-x86/bin/dex2oat64"
	"out/host/linux-x86/bin/oatdump"
	"out/soong/.intermediates/art/dalvikvm/dalvikvm/android_arm64_armv8-a_apex31/dalvikvm64"
	"out/soong/.intermediates/art/dex2oat/dex2oat/android_arm64_armv8-a_apex31/dex2oat64"
	"out/soong/.intermediates/art/runtime/libart/android_arm64_armv8-a_shared_apex31/libart.so"
	"out/soong/.intermediates/art/libartbase/libartbase/android_arm64_armv8-a_shared_apex31/libartbase.so"
	"out/soong/.intermediates/art/libdexfile/libdexfile/android_arm64_armv8-a_shared_apex31/libdexfile.so"
	"out/soong/.intermediates/art/libprofile/libprofile/android_arm64_armv8-a_shared_apex31/libprofile.so"
	"out/soong/.intermediates/art/openjdkjvm/libopenjdkjvm/android_arm64_armv8-a_shared_apex31/libopenjdkjvm.so"
	"out/soong/.intermediates/art/sigchainlib/libsigchain/android_arm64_armv8-a_shared_apex31/libsigchain.so"
	"out/soong/.intermediates/art/libnativeloader/libnativeloader/android_arm64_armv8-a_shared_apex31/libnativeloader.so"
	"out/soong/.intermediates/art/libnativebridge/libnativebridge/android_arm64_armv8-a_shared_apex31/libnativebridge.so"
	"out/soong/.intermediates/art/libartpalette/libartpalette/android_arm64_armv8-a_shared_apex31/libartpalette.so"
	"${LIBC}"   # with our allocator (os/patches/scudo)
)

echo "Building ART host + ARM64 targets in ${TREE} (-j${JOBS}) ..."
t0="$(date +%s)"
(
	cd "${TREE}"
	export TARGET_BUILD_APPS=com.android.art
	export TARGET_PRODUCT=module_arm64
	export TARGET_RELEASE=trunk_staging
	export TARGET_BUILD_VARIANT=userdebug
	export TARGET_BUILD_UNBUNDLED=true
	export SOONG_ALLOW_MISSING_DEPENDENCIES=true
	export SKIP_ABI_CHECKS=true
	export SOONG_NINJA=ninja
	export ART_USE_READ_BARRIER=false
	export ART_DEFAULT_GC_TYPE=CMS
	export ART_USE_EXPLICIT_FAULT_CHECKS=true
	export ART_SHARED_BOOT_OAT=true
	build/soong/soong_ui.bash --make-mode "-j${JOBS}" "${TARGETS[@]}"
)
t1="$(date +%s)"

mkdir -p "${OUT}/host/bin" "${OUT}/arm64/bin" "${OUT}/arm64/lib64"
install -m 0755 "${TREE}/out/host/linux-x86/bin/dex2oat64" "${OUT}/host/bin/dex2oat64"
install -m 0755 "${TREE}/out/host/linux-x86/bin/oatdump" "${OUT}/host/bin/oatdump"
install -m 0755 "${INTER}/dalvikvm/dalvikvm/android_arm64_armv8-a_apex31/dalvikvm64" "${OUT}/arm64/bin/dalvikvm64"
install -m 0755 "${INTER}/dex2oat/dex2oat/android_arm64_armv8-a_apex31/dex2oat64" "${OUT}/arm64/bin/dex2oat64"

for lib in \
	"runtime/libart/android_arm64_armv8-a_shared_apex31/libart.so" \
	"libartbase/libartbase/android_arm64_armv8-a_shared_apex31/libartbase.so" \
	"libdexfile/libdexfile/android_arm64_armv8-a_shared_apex31/libdexfile.so" \
	"libprofile/libprofile/android_arm64_armv8-a_shared_apex31/libprofile.so" \
	"openjdkjvm/libopenjdkjvm/android_arm64_armv8-a_shared_apex31/libopenjdkjvm.so" \
	"sigchainlib/libsigchain/android_arm64_armv8-a_shared_apex31/libsigchain.so" \
	"libnativeloader/libnativeloader/android_arm64_armv8-a_shared_apex31/libnativeloader.so" \
	"libnativebridge/libnativebridge/android_arm64_armv8-a_shared_apex31/libnativebridge.so" \
	"libartpalette/libartpalette/android_arm64_armv8-a_shared_apex31/libartpalette.so"
do
	install -m 0644 "${INTER}/${lib}" "${OUT}/arm64/lib64/$(basename "${lib}")"
done

mkdir -p "${OUT}/arm64/bionic"
install -m 0644 "${TREE}/${LIBC}" "${OUT}/arm64/bionic/libc.so"

echo "Build finished in $((t1 - t0))s. Outputs in ${OUT}:"
find "${OUT}/host" "${OUT}/arm64" -type f -printf '  %-36P %10s bytes\n' | sort

if [[ "${SKIP_BOOT_IMAGE}" != "1" && -x "${SCRIPT_DIR}/bootimage.sh" ]]; then
	"${SCRIPT_DIR}/bootimage.sh" --art="${OUT}" --jobs="${JOBS}"
fi
