#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Step 7 test: run two dalvikvm64 Hello processes simultaneously under NX2Phone's
# runtime and prove boot.oat is mapped only once at the same VA while each process
# gets its own relocated boot.art below 4 GiB. Measures 1-proc vs 2-proc peak RAM.
# Project maintainer: EreCore (Dean Schroeder)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

DISK="${REPO_ROOT}/build-art/disk-art"
WORK_BASE="${REPO_ROOT}/build-art/run-shared-rt"
CPU_REQ="${CPU:-cortex-a78ae}"
CPU_QEMU="${CPU_REQ}"
if [[ "${CPU_QEMU}" == "signed" ]]; then
	CPU_QEMU="max,pauth-impdef=on,sve=off,sme=off"
fi

fail() {
	echo "FAIL: $*" >&2
	exit 1
}

BCP_LOCATIONS="/apex/com.android.art/javalib/core-oj.jar:/apex/com.android.art/javalib/core-libart.jar:/apex/com.android.art/javalib/okhttp.jar:/apex/com.android.art/javalib/bouncycastle.jar:/apex/com.android.art/javalib/apache-xml.jar:/system/framework/framework.jar:/system/framework/framework-graphics.jar:/system/framework/framework-location.jar:/system/framework/ext.jar:/system/framework/telephony-common.jar:/system/framework/voip-common.jar:/system/framework/ims-common.jar:/system/framework/framework-ondeviceintelligence-platform.jar:/apex/com.android.i18n/javalib/core-icu4j.jar"

# Ensure Hello.odex and the ART disk image are up-to-date.
if [[ "${SKIP_PREP:-0}" != "1" ]]; then
	echo "=== [1/3] Ensuring ART disk image and Hello.odex are up-to-date ==="
	SKIP_RUN_CHECK=1 "${SCRIPT_DIR}/hello-rt.sh" >/dev/null 2>&1 || true
fi
[[ -f "${DISK}/root.000" ]] || fail "missing ${DISK}/root.000 (run tests/art/hello-rt.sh first)"

GUEST_COMMON='
export PATH=/system/bin:/apex/com.android.art/bin:/apex/com.android.runtime/bin
export ANDROID_ROOT=/system
export ANDROID_DATA=/data
export ANDROID_ART_ROOT=/apex/com.android.art
export ANDROID_I18N_ROOT=/apex/com.android.i18n
export ANDROID_TZDATA_ROOT=/apex/com.android.tzdata
export BOOTCLASSPATH="'"${BCP_LOCATIONS}"'"
DALVIK="/apex/com.android.art/bin/dalvikvm64 -Xbootclasspath:'"${BCP_LOCATIONS}"' -Ximage:/data/boot/boot.art -Xusejit:false -Xgc:CMS -Xnoimage-dex2oat -cp /data/hello/Hello.jar Hello"
'

echo "=== [2/3] 1-process baseline (for exact 2nd-process RAM delta) ==="
ONE_DIR="${WORK_BASE}-one-${CPU_REQ}"
rm -rf "${ONE_DIR}"
mkdir -p "${ONE_DIR}"
ONE_CMD="${GUEST_COMMON}"'
rm -f /tmp/p1.ready /tmp/p1.go /tmp/p1.maps
echo G > /tmp/p1.go
$DALVIK --uptime --barrier /tmp/p1.ready /tmp/p1.go /tmp/p1.maps
echo "=== P1_MAPS ==="
grep -E "boot\.oat|boot\.art|Hello\.odex" /tmp/p1.maps || true
'
rc=0
WORK="${ONE_DIR}/sim" CPU="${CPU_QEMU}" LIMIT="${LIMIT:-120}" \
	"${REPO_ROOT}/tools/disk/sim_run.sh" "${DISK}" /system/bin/sh -c "${ONE_CMD}" \
	> "${ONE_DIR}/out.txt" 2> "${ONE_DIR}/err.txt" || rc=$?
if (( rc != 0 )); then
	cat "${ONE_DIR}/out.txt" >&2 || true
	cat "${ONE_DIR}/err.txt" >&2 || true
	fail "1-process baseline exited ${rc}"
fi
LOG1="$(ls "${ONE_DIR}/sim"/NX2Diagnostics/NX2Phone/run-*/master.log | tail -1)"
grep -qx 'ALL_OK' "${ONE_DIR}/out.txt" || fail "1-process baseline missing ALL_OK"
peak1="$(sed -n 's/.*nx2run end:.*peak=\([0-9][0-9]*\) MiB.*/\1/p' "${LOG1}" | tail -1)"
base1="$(sed -n 's/.*nx2run end:.*mem used=\([0-9][0-9]*\) MiB.*/\1/p' "${LOG1}" | tail -1)"
maps1_count="$(grep -c 'MapJitImage /data/boot/arm64/boot\.oat ' "${LOG1}" || true)"
(( maps1_count == 1 )) || fail "expected 1 MapJitImage for boot.oat in 1-proc run, got ${maps1_count}"
echo "1-process baseline OK: kernel=${base1} MiB, peak=${peak1} MiB (delta=$((peak1 - base1)) MiB), boot.oat MapJitImage=${maps1_count}"

echo "=== [3/3] 2 concurrent dalvikvm64 processes sharing boot.oat ==="
TWO_DIR="${WORK_BASE}-two-${CPU_REQ}"
rm -rf "${TWO_DIR}"
mkdir -p "${TWO_DIR}"
TWO_CMD="${GUEST_COMMON}"'
rm -f /tmp/p1.ready /tmp/p2.ready /tmp/p1.go /tmp/p2.go /tmp/p1.maps /tmp/p2.maps /tmp/p1.out /tmp/p2.out
mkfifo /tmp/p1.ready /tmp/p2.ready /tmp/p1.go /tmp/p2.go
$DALVIK --uptime --barrier /tmp/p1.ready /tmp/p1.go /tmp/p1.maps > /tmp/p1.out 2>&1 &
pid1=$!
# Block cleanly in shell builtin read (zero subprocesses spawned while P1/P2 are live).
read r1 < /tmp/p1.ready
$DALVIK --uptime --barrier /tmp/p2.ready /tmp/p2.go /tmp/p2.maps > /tmp/p2.out 2>&1 &
pid2=$!
read r2 < /tmp/p2.ready
echo "BOTH_LIVE=1"
echo G > /tmp/p1.go
echo G > /tmp/p2.go
rc1=0; rc2=0
wait $pid1 || rc1=$?
wait $pid2 || rc2=$?
echo "=== P1_BOOT_MAPS ==="
grep -E "boot\.oat|boot\.art|Hello\.odex" /tmp/p1.maps || true
echo "=== P1_LOW_MAPS ==="
grep -E "^[0-9a-f]{7,8}-[0-9a-f]{7,8} r" /tmp/p1.maps || true
echo "=== P2_BOOT_MAPS ==="
grep -E "boot\.oat|boot\.art|Hello\.odex" /tmp/p2.maps || true
echo "=== P2_LOW_MAPS ==="
grep -E "^[0-9a-f]{7,8}-[0-9a-f]{7,8} r" /tmp/p2.maps || true
echo "=== P1_OUT (rc=$rc1) ==="
cat /tmp/p1.out
echo "=== P2_OUT (rc=$rc2) ==="
cat /tmp/p2.out
[ "$rc1" -eq 0 ] && [ "$rc2" -eq 0 ]
'
rc=0
WORK="${TWO_DIR}/sim" CPU="${CPU_QEMU}" LIMIT="${LIMIT:-180}" \
	"${REPO_ROOT}/tools/disk/sim_run.sh" "${DISK}" /system/bin/sh -c "${TWO_CMD}" \
	> "${TWO_DIR}/out.txt" 2> "${TWO_DIR}/err.txt" || rc=$?

cat "${TWO_DIR}/out.txt"
LOG2="$(ls "${TWO_DIR}/sim"/NX2Diagnostics/NX2Phone/run-*/master.log 2>/dev/null | tail -1 || true)"
if (( rc != 0 )); then
	cat "${TWO_DIR}/err.txt" >&2 || true
	[[ -n "${LOG2}" ]] && tail -60 "${LOG2}" >&2
	fail "2-process run exited ${rc}"
fi
[[ -n "${LOG2}" ]] || fail "master.log not found for 2-process run"

if grep -qE ' (CRASH|FATAL) |\[9010\]|SIGSEGV|SIGBUS|SIGILL|SIGABRT' "${LOG2}"; then
	grep -E ' (CRASH|FATAL) |\[9010\]|SIGSEGV|SIGBUS|SIGILL|SIGABRT' "${LOG2}" | head -10 >&2
	fail "CPU exception or fatal signal in ${LOG2}"
fi

grep -qx 'BOTH_LIVE=1' "${TWO_DIR}/out.txt" || fail "both processes were not live simultaneously"
all_ok_cnt="$(grep -cx 'ALL_OK' "${TWO_DIR}/out.txt" || true)"
(( all_ok_cnt == 2 )) || fail "expected 2 ALL_OK outputs, got ${all_ok_cnt}"

# Prove boot.oat was mapped ONLY ONCE across both concurrent processes.
maps2_count="$(grep -c 'MapJitImage /data/boot/arm64/boot\.oat ' "${LOG2}" || true)"
loaded_count="$(grep -c 'shared ELF loaded /data/boot/arm64/boot\.oat ' "${LOG2}" || true)"
hit_count="$(grep -c 'shared ELF hit /data/boot/arm64/boot\.oat ' "${LOG2}" || true)"
(( maps2_count == 1 )) || fail "expected exactly 1 MapJitImage for boot.oat across 2 processes, got ${maps2_count}"
(( loaded_count == 1 )) || fail "expected 1 shared ELF loaded for boot.oat, got ${loaded_count}"
(( hit_count == 1 )) || fail "expected 1 shared ELF hit for boot.oat, got ${hit_count}"

# Extract boot.oat virtual addresses from both processes' /proc/self/maps and prove they match.
p1_oat="$(awk '/=== P1_BOOT_MAPS ===/{f=1;next} /^===/{f=0} f && /boot\.oat/ {print $1; exit}' "${TWO_DIR}/out.txt")"
p2_oat="$(awk '/=== P2_BOOT_MAPS ===/{f=1;next} /^===/{f=0} f && /boot\.oat/ {print $1; exit}' "${TWO_DIR}/out.txt")"
[[ -n "${p1_oat}" && "${p1_oat}" == "${p2_oat}" ]] || fail "boot.oat VA mismatch: P1=${p1_oat} P2=${p2_oat}"

# Extract the 53 MiB boot.art low-4GiB mapping from both processes and prove distinct VAs < 4 GiB.
p1_art="$(awk '/=== P1_LOW_MAPS ===/{f=1;next} /^===/{f=0} f {split($1,a,"-"); s=strtonum("0x"a[1]); e=strtonum("0x"a[2]); if (e-s > 50000000 && e-s < 60000000) {print $1; exit}}' "${TWO_DIR}/out.txt")"
p2_art="$(awk '/=== P2_LOW_MAPS ===/{f=1;next} /^===/{f=0} f {split($1,a,"-"); s=strtonum("0x"a[1]); e=strtonum("0x"a[2]); if (e-s > 50000000 && e-s < 60000000) {print $1; exit}}' "${TWO_DIR}/out.txt")"
[[ -n "${p1_art}" && -n "${p2_art}" && "${p1_art}" != "${p2_art}" ]] || fail "boot.art VAs not distinct: P1=${p1_art} P2=${p2_art}"

peak2="$(sed -n 's/.*nx2run end:.*peak=\([0-9][0-9]*\) MiB.*/\1/p' "${LOG2}" | tail -1)"
base2="$(sed -n 's/.*nx2run end:.*mem used=\([0-9][0-9]*\) MiB.*/\1/p' "${LOG2}" | tail -1)"
delta_p2=$(( peak2 - peak1 ))

echo "--- master.log shared boot.oat & memory summary ---"
grep -E 'MapJitImage /data/boot/arm64/boot\.oat|shared ELF|read-only files in common|low-4GiB window|nx2run end|dalvikvm64.*ended, status' "${LOG2}"
echo "SHARED_BOOT_OAT_PROVEN: MapJitImage=1, shared_hit=1, boot.oat VA=${p1_oat} (identical in P1 & P2)"
echo "DISTINCT_BOOT_ART_PROVEN: P1=${p1_art}, P2=${p2_art}"
echo "MEMORY_DELTA: 1-proc peak=${peak1} MiB (base=${base1} MiB), 2-proc peak=${peak2} MiB (base=${base2} MiB), 2nd-proc cost=+${delta_p2} MiB"
echo "PASS: tests/art/shared-rt.sh (CPU=${CPU_REQ})"
