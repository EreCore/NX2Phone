#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Step 6 test: run AOT-compiled Hello under NX2Phone's own runtime (sim_run.sh).
# Checks all step 4 outputs, zero CPU exceptions/signals, zero tagged accesses
# (ONLY_TAGS=1 access.sh), time to main, and memory usage. Supports CPU=signed.
# Project maintainer: EreCore (Dean Schroeder)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

PKG="${NX2P_PACKAGE:-${REPO_ROOT}/external/package}"
ART_OUT="${REPO_ROOT}/build-art/out"
HELLO_DIR="${REPO_ROOT}/build-art/test-hello"
OVERLAY="${REPO_ROOT}/build-art/overlay-art"
DISK="${REPO_ROOT}/build-art/disk-art"
WORK_BASE="${REPO_ROOT}/build-art/run-hello-rt"
D8="${NX2P_D8:-${REPO_ROOT}/external/tools/build-tools/d8}"
JDK_BIN="${REPO_ROOT}/build-art/tree/prebuilts/jdk/jdk21/linux-x86/bin"
JOBS="${JOBS:-8}"
if (( JOBS > 14 )); then
	JOBS=14
fi

CPU_REQ="${CPU:-cortex-a78ae}"
CPU_QEMU="${CPU_REQ}"
if [[ "${CPU_QEMU}" == "signed" ]]; then
	CPU_QEMU="max,pauth-impdef=on,sve=off,sme=off"
fi

fail() {
	echo "FAIL: $*" >&2
	exit 1
}

require_file() {
	[[ -e "$1" ]] || fail "missing required file $1 ($2)"
}

require_file "${ART_OUT}/arm64/bin/dalvikvm64" "run tools/art/build.sh first"
require_file "${ART_OUT}/arm64/lib64/libart.so" "run tools/art/build.sh first"
require_file "${ART_OUT}/boot/arm64/boot.art" "run tools/art/bootimage.sh first"
require_file "${ART_OUT}/boot/arm64/boot.oat" "run tools/art/bootimage.sh first"
require_file "${ART_OUT}/boot/arm64/boot.vdex" "run tools/art/bootimage.sh first"
require_file "${REPO_ROOT}/build-sim/rt/nx2run" "run tools/build/build.sh sim first"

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
BCP_LOCATIONS="$(IFS=:; echo "${BCP_JARS[*]}")"

# 1. Build Hello.jar + Hello.odex if missing or stale.
if [[ ! -f "${HELLO_DIR}/Hello.jar" || ! -f "${HELLO_DIR}/oat/arm64/Hello.odex" || ! -f "${HELLO_DIR}/oat/arm64/Hello.vdex" \
      || "${SCRIPT_DIR}/Hello.java" -nt "${HELLO_DIR}/oat/arm64/Hello.odex" \
      || "${ART_OUT}/boot/arm64/boot.art" -nt "${HELLO_DIR}/oat/arm64/Hello.odex" ]]; then
	echo "=== [1/4] Compiling Hello.java -> Hello.jar -> Hello.odex ==="
	if [[ -x "${JDK_BIN}/javac" ]]; then
		export PATH="${JDK_BIN}:${PATH}"
	fi
	BCP_HOST_LIST=()
	for j in "${BCP_JARS[@]}"; do
		BCP_HOST_LIST+=("${PKG}${j}")
	done
	BCP_HOST="$(IFS=:; echo "${BCP_HOST_LIST[*]}")"
	mkdir -p "${HELLO_DIR}/classes" "${HELLO_DIR}/oat/arm64"
	rm -rf "${HELLO_DIR}/classes"/* "${HELLO_DIR}/Hello.jar" "${HELLO_DIR}/oat/arm64"/Hello.*
	javac --release 17 -d "${HELLO_DIR}/classes" "${SCRIPT_DIR}/Hello.java"
	"${D8}" --min-api 35 --output "${HELLO_DIR}/Hello.jar" "${HELLO_DIR}/classes"/*.class
	"${ART_OUT}/host/bin/dex2oat64" \
		-j"${JOBS}" \
		--instruction-set=arm64 \
		--instruction-set-variant=cortex-a76 \
		--instruction-set-features=default \
		--compiler-filter=speed \
		--explicit-fault-checks \
		--boot-image="${ART_OUT}/boot/boot.art" \
		--android-root="${PKG}/system" \
		--dex-file="${HELLO_DIR}/Hello.jar" \
		--dex-location=/data/hello/Hello.jar \
		--oat-file="${HELLO_DIR}/oat/arm64/Hello.odex" \
		--output-vdex="${HELLO_DIR}/oat/arm64/Hello.vdex" \
		--no-generate-debug-info \
		--avoid-storing-invocation \
		--runtime-arg -Xgc:CMS \
		--runtime-arg -Xno-sig-chain \
		--runtime-arg "-Xbootclasspath:${BCP_HOST}" \
		--runtime-arg "-Xbootclasspath-locations:${BCP_LOCATIONS}"
else
	echo "=== [1/4] Using existing Hello.jar + Hello.odex ==="
fi

# 2. Prepare overlay + ext4 disk image via disk.py.
build_disk() {
	rm -rf "${OVERLAY}"
	mkdir -p \
		"${OVERLAY}/apex/com.android.art/bin" \
		"${OVERLAY}/apex/com.android.art/lib64" \
		"${OVERLAY}/data/boot/arm64" \
		"${OVERLAY}/data/hello/oat/arm64" \
		"${OVERLAY}/linkerconfig" \
		"${OVERLAY}/system/etc"

	install -m 0755 "${ART_OUT}/arm64/bin/dalvikvm64" "${OVERLAY}/apex/com.android.art/bin/dalvikvm64"
	install -m 0755 "${ART_OUT}/arm64/bin/dex2oat64" "${OVERLAY}/apex/com.android.art/bin/dex2oat64"
	for lib in "${ART_OUT}/arm64/lib64"/*.so; do
		install -m 0644 "${lib}" "${OVERLAY}/apex/com.android.art/lib64/$(basename "${lib}")"
	done

	install -m 0644 "${ART_OUT}/boot/arm64/boot.art" "${OVERLAY}/data/boot/arm64/boot.art"
	install -m 0644 "${ART_OUT}/boot/arm64/boot.oat" "${OVERLAY}/data/boot/arm64/boot.oat"
	install -m 0644 "${ART_OUT}/boot/arm64/boot.vdex" "${OVERLAY}/data/boot/arm64/boot.vdex"

	install -m 0644 "${HELLO_DIR}/Hello.jar" "${OVERLAY}/data/hello/Hello.jar"
	install -m 0644 "${HELLO_DIR}/oat/arm64/Hello.odex" "${OVERLAY}/data/hello/oat/arm64/Hello.odex"
	install -m 0644 "${HELLO_DIR}/oat/arm64/Hello.vdex" "${OVERLAY}/data/hello/oat/arm64/Hello.vdex"

	local apex_extra=""
	for d in "${PKG}/apex"/*/lib64; do
		[[ -d "${d}" ]] || continue
		local aname="$(basename "$(dirname "${d}")")"
		case "${aname}" in
			com.android.art|com.android.runtime|com.android.media.swcodec) continue ;;
		esac
		apex_extra="${apex_extra}:/apex/${aname}/lib64"
	done
	local search_common="/apex/com.android.art/lib64:/apex/com.android.runtime/lib64/bionic${apex_extra}:/system/lib64:/system_ext/lib64:/product/lib64:/vendor/lib64"
	local search_system="/system/lib64:/apex/com.android.art/lib64:/apex/com.android.runtime/lib64/bionic${apex_extra}:/system_ext/lib64:/product/lib64:/vendor/lib64"
	cat > "${OVERLAY}/linkerconfig/ld.config.txt" <<EOF
dir.art = /apex/com.android.art
dir.system = /system
[art]
additional.namespaces = system,com_android_art,com_android_i18n,com_android_conscrypt
namespace.default.isolated = false
namespace.default.visible = true
namespace.default.search.paths = ${search_common}
namespace.default.links = system,com_android_art,com_android_i18n,com_android_conscrypt
namespace.default.link.system.allow_all_shared_libs = true
namespace.default.link.com_android_art.allow_all_shared_libs = true
namespace.default.link.com_android_i18n.allow_all_shared_libs = true
namespace.default.link.com_android_conscrypt.allow_all_shared_libs = true
namespace.system.isolated = false
namespace.system.visible = true
namespace.system.search.paths = ${search_system}
namespace.system.links = default
namespace.system.link.default.allow_all_shared_libs = true
namespace.com_android_art.isolated = false
namespace.com_android_art.visible = true
namespace.com_android_art.search.paths = ${search_common}
namespace.com_android_art.links = default,system
namespace.com_android_art.link.default.allow_all_shared_libs = true
namespace.com_android_art.link.system.allow_all_shared_libs = true
namespace.com_android_i18n.isolated = false
namespace.com_android_i18n.visible = true
namespace.com_android_i18n.search.paths = /apex/com.android.i18n/lib64:${search_system}
namespace.com_android_i18n.links = default,system
namespace.com_android_i18n.link.default.allow_all_shared_libs = true
namespace.com_android_i18n.link.system.allow_all_shared_libs = true
namespace.com_android_conscrypt.isolated = false
namespace.com_android_conscrypt.visible = true
namespace.com_android_conscrypt.search.paths = /apex/com.android.conscrypt/lib64:${search_system}
namespace.com_android_conscrypt.links = default,system
namespace.com_android_conscrypt.link.default.allow_all_shared_libs = true
namespace.com_android_conscrypt.link.system.allow_all_shared_libs = true
[system]
additional.namespaces = com_android_art,com_android_i18n,com_android_conscrypt
namespace.default.isolated = false
namespace.default.visible = true
namespace.default.search.paths = ${search_system}
namespace.default.links = com_android_art,com_android_i18n,com_android_conscrypt
namespace.default.link.com_android_art.allow_all_shared_libs = true
namespace.default.link.com_android_i18n.allow_all_shared_libs = true
namespace.default.link.com_android_conscrypt.allow_all_shared_libs = true
namespace.com_android_art.isolated = false
namespace.com_android_art.visible = true
namespace.com_android_art.search.paths = ${search_common}
namespace.com_android_art.links = default
namespace.com_android_art.link.default.allow_all_shared_libs = true
namespace.com_android_i18n.isolated = false
namespace.com_android_i18n.visible = true
namespace.com_android_i18n.search.paths = /apex/com.android.i18n/lib64:${search_system}
namespace.com_android_i18n.links = default
namespace.com_android_i18n.link.default.allow_all_shared_libs = true
namespace.com_android_conscrypt.isolated = false
namespace.com_android_conscrypt.visible = true
namespace.com_android_conscrypt.search.paths = /apex/com.android.conscrypt/lib64:${search_system}
namespace.com_android_conscrypt.links = default
namespace.com_android_conscrypt.link.default.allow_all_shared_libs = true
EOF

	cat > "${OVERLAY}/system/etc/public.libraries.txt" <<EOF
libbinder_ndk.so
libc.so
libdl.so
libicu.so
libicui18n.so
libicuuc.so
liblog.so
libm.so
libnativehelper.so
libz.so
EOF

	cat > "${OVERLAY}/data/hello/run-hello.sh" <<EOF
#!/system/bin/sh
set -e
export PATH=/system/bin:/apex/com.android.art/bin:/apex/com.android.runtime/bin
export ANDROID_ROOT=/system
export ANDROID_DATA=/data
export ANDROID_ART_ROOT=/apex/com.android.art
export ANDROID_I18N_ROOT=/apex/com.android.i18n
export ANDROID_TZDATA_ROOT=/apex/com.android.tzdata
export BOOTCLASSPATH=${BCP_LOCATIONS}
read t0 _ < /proc/uptime
echo "T0_UPTIME=\$t0"
/apex/com.android.art/bin/dalvikvm64 \\
	-Xbootclasspath:${BCP_LOCATIONS} \\
	-Ximage:/data/boot/boot.art \\
	-Xusejit:false \\
	-Xgc:CMS \\
	-Xnoimage-dex2oat \\
	-cp /data/hello/Hello.jar \\
	Hello --uptime "\$@"
read t1 _ < /proc/uptime
echo "T1_UPTIME=\$t1"
EOF
	chmod 0755 "${OVERLAY}/data/hello/run-hello.sh"

	cat > "${OVERLAY}/rights.txt" <<EOF
/apex/com.android.art/bin/dalvikvm64 0755 0 2000 u:object_r:system_file:s0
/apex/com.android.art/bin/dex2oat64 0755 0 2000 u:object_r:dex2oat_exec:s0
/system/etc/public.libraries.txt 0644 0 0 u:object_r:system_file:s0
/linkerconfig/ld.config.txt 0644 0 0 u:object_r:linkerconfig_file:s0
/data/boot 0755 0 0 u:object_r:system_data_file:s0
/data/boot/arm64 0755 0 0 u:object_r:system_data_file:s0
/data/boot/arm64/boot.art 0644 0 0 u:object_r:system_data_file:s0
/data/boot/arm64/boot.oat 0644 0 0 u:object_r:system_data_file:s0
/data/boot/arm64/boot.vdex 0644 0 0 u:object_r:system_data_file:s0
/data/hello 0755 0 0 u:object_r:system_data_file:s0
/data/hello/Hello.jar 0644 0 0 u:object_r:system_data_file:s0
/data/hello/run-hello.sh 0755 0 0 u:object_r:system_data_file:s0
/data/hello/oat 0755 0 0 u:object_r:system_data_file:s0
/data/hello/oat/arm64 0755 0 0 u:object_r:system_data_file:s0
/data/hello/oat/arm64/Hello.odex 0644 0 0 u:object_r:system_data_file:s0
/data/hello/oat/arm64/Hello.vdex 0644 0 0 u:object_r:system_data_file:s0
EOF
	for lib in "${ART_OUT}/arm64/lib64"/*.so; do
		printf '/apex/com.android.art/lib64/%s 0644 1000 1000 u:object_r:system_lib_file:s0\n' \
			"$(basename "${lib}")" >> "${OVERLAY}/rights.txt"
	done

	python3 "${REPO_ROOT}/tools/disk/disk.py" "${PKG}" \
		"${REPO_ROOT}/os/art/disk-art.txt" "${DISK}" --over "${OVERLAY}"
}

DISK_STAMP="${DISK}/stamp"
NEED_DISK=0
if [[ "${NEW:-0}" == "1" || ! -f "${DISK}/root.000" || ! -f "${DISK_STAMP}" ]]; then
	NEED_DISK=1
else
	for dep in \
		"${REPO_ROOT}/os/art/disk-art.txt" \
		"${ART_OUT}/arm64/bin/dalvikvm64" \
		"${ART_OUT}/arm64/lib64/libart.so" \
		"${ART_OUT}/boot/arm64/boot.art" \
		"${ART_OUT}/boot/arm64/boot.oat" \
		"${HELLO_DIR}/oat/arm64/Hello.odex" \
		"${BASH_SOURCE[0]}"
	do
		if [[ "${dep}" -nt "${DISK_STAMP}" ]]; then
			NEED_DISK=1
			break
		fi
	done
fi

if (( NEED_DISK )); then
	echo "=== [2/4] Building ART disk image in ${DISK} ==="
	build_disk
	touch "${DISK_STAMP}"
else
	echo "=== [2/4] Reusing up-to-date ART disk image in ${DISK} ==="
fi

if [[ "${SKIP_RUN_CHECK:-0}" == "1" ]]; then
	exit 0
fi

echo "=== [3/4] Running Hello under NX2Phone runtime (CPU=${CPU_REQ} -> ${CPU_QEMU}) ==="
RUN_DIR="${WORK_BASE}-${CPU_REQ}"
rm -rf "${RUN_DIR}"
mkdir -p "${RUN_DIR}"
OUT="${RUN_DIR}/hello.out"
ERR="${RUN_DIR}/hello.err"

rc=0
WORK="${RUN_DIR}/sim" CPU="${CPU_QEMU}" LIMIT="${LIMIT:-120}" \
	"${REPO_ROOT}/tools/disk/sim_run.sh" "${DISK}" /system/bin/sh /data/hello/run-hello.sh \
	> "${OUT}" 2> "${ERR}" || rc=$?

cat "${OUT}"
if (( rc != 0 )); then
	cat "${ERR}" >&2
	LOG="$(ls "${RUN_DIR}/sim"/NX2Diagnostics/NX2Phone/run-*/master.log 2>/dev/null | tail -1 || true)"
	if [[ -n "${LOG}" ]]; then
		echo "--- tail master.log ---" >&2
		tail -60 "${LOG}" >&2
	fi
	fail "sim_run.sh exited with ${rc}"
fi
LOG="$(ls "${RUN_DIR}/sim"/NX2Diagnostics/NX2Phone/run-*/master.log 2>/dev/null | tail -1 || true)"
[[ -n "${LOG}" ]] || fail "master.log not found in ${RUN_DIR}/sim"

grep -qx 'HELLO_OK sum=1511632' "${OUT}" || fail "missing HELLO_OK sum=1511632"
grep -qx 'NPE_OK count=3' "${OUT}" || fail "missing NPE_OK count=3"
grep -qx 'AIOOBE_OK count=2' "${OUT}" || fail "missing AIOOBE_OK count=2"
soe_depth="$(sed -n 's/^SOE_OK depth=\([0-9][0-9]*\)$/\1/p' "${OUT}")"
(( ${soe_depth:-0} >= 50 )) || fail "missing or shellow SOE_OK depth (got: ${soe_depth:-none})"
grep -qx 'GC_OK acc=8164' "${OUT}" || fail "missing GC_OK acc=8164"
grep -qx 'ALL_OK' "${OUT}" || fail "missing ALL_OK"

if grep -qE ' (CRASH|FATAL) |\[9010\]|SIGSEGV|SIGBUS|SIGILL|SIGABRT' "${LOG}"; then
	grep -E ' (CRASH|FATAL) |\[9010\]|SIGSEGV|SIGBUS|SIGILL|SIGABRT' "${LOG}" | head -10 >&2
	fail "CPU exception or fatal signal recorded in ${LOG}"
fi

echo "--- Runtime metrics from master.log ---"
grep -E 'nx2run end|low-4GiB|boot\.oat|Hello\.odex|dalvikvm64|memory:|images:' "${LOG}" | tail -20 || true
t0_up="$(sed -n 's/^T0_UPTIME=\([0-9.]*\)$/\1/p' "${OUT}" | head -1)"
tm_up="$(sed -n 's/^MAIN_UPTIME=\([0-9.]*\)$/\1/p' "${OUT}" | head -1)"
t1_up="$(sed -n 's/^T1_UPTIME=\([0-9.]*\)$/\1/p' "${OUT}" | head -1)"
if [[ -n "${t0_up}" && -n "${tm_up}" && -n "${t1_up}" ]]; then
	awk -v t0="${t0_up}" -v tm="${tm_up}" -v t1="${t1_up}" \
		'BEGIN { printf "TIMING: time_to_main=%.2f s, total_dalvikvm=%.2f s (t0=%.2f main=%.2f t1=%.2f)\n", tm - t0, t1 - t0, t0, tm, t1 }'
fi
cat "${ERR}"

echo "=== [4/4] Checking tagged-pointer accesses (ONLY_TAGS=1 access.sh) ==="
TAG_DIR="${WORK_BASE}-tags-${CPU_REQ}"
rm -rf "${TAG_DIR}"
mkdir -p "${TAG_DIR}"
tag_rc=0
ONLY_TAGS=1 WORK="${TAG_DIR}/sim" CPU="${CPU_QEMU}" LIMIT="${LIMIT:-180}" \
	"${REPO_ROOT}/tools/access/access.sh" "${DISK}" /system/bin/sh /data/hello/run-hello.sh \
	> "${TAG_DIR}/hello.out" 2> "${TAG_DIR}/hello.err" || tag_rc=$?
if (( tag_rc != 0 )); then
	cat "${TAG_DIR}/hello.out" >&2 || true
	cat "${TAG_DIR}/hello.err" >&2 || true
	fail "access.sh exited with ${tag_rc}"
fi

grep -qx 'ALL_OK' "${TAG_DIR}/hello.out" || fail "ONLY_TAGS=1 run did not reach ALL_OK"
cat "${TAG_DIR}/hello.err"
grep -qE '^TAGGED 0 accesses ' "${TAG_DIR}/hello.err" || fail "tagged-pointer accesses detected (see ${TAG_DIR}/hello.err)"

echo "PASS: tests/art/hello-rt.sh (CPU=${CPU_REQ}, SOE depth=${soe_depth}, tagged=0)"
