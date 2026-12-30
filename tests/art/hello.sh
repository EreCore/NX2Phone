#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Step 4 test: AOT-compile Hello.java and prove signal-free ARM64 OAT execution under QEMU.
# Project maintainer: EreCore (Dean Schroeder)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

PKG="${NX2P_PACKAGE:-${REPO_ROOT}/external/package}"
TOOLS="${NX2P_TOOLS:-${REPO_ROOT}/external/toolchain/host/usr/bin}"
TOOLS_LIB="${TOOLS}/../lib"
TREE="${REPO_ROOT}/build-art/tree"
OUT="${REPO_ROOT}/build-art/out"
WORK="${REPO_ROOT}/build-art/test-hello"
ROOT="${REPO_ROOT}/build-art/test-root"
D8="${NX2P_D8:-${REPO_ROOT}/external/tools/build-tools/d8}"
JDK_BIN="${TREE}/prebuilts/jdk/jdk21/linux-x86/bin"
JOBS="${JOBS:-12}"

QEMU="${TOOLS}/qemu-aarch64"
OBJDUMP="${TOOLS}/aarch64-linux-gnu-objdump"
DEX2OAT="${OUT}/host/bin/dex2oat64"
OATDUMP="${OUT}/host/bin/oatdump"

SIG_TRACE="trace:user_queue_signal,trace:user_handle_signal,trace:user_host_signal,trace:user_setup_rt_frame,trace:user_do_rt_sigreturn"

if (( JOBS > 14 )); then
	JOBS=14
fi

fail() {
	echo "FAIL: $*" >&2
	exit 1
}

require_file() {
	local p="$1"
	local hint="$2"
	[[ -e "${p}" ]] || fail "missing required file ${p} (${hint})"
}

require_file "${DEX2OAT}" "run tools/art/build.sh first"
require_file "${OATDUMP}" "run tools/art/build.sh first"
require_file "${OUT}/arm64/bin/dalvikvm64" "run tools/art/build.sh first"
require_file "${OUT}/arm64/lib64/libart.so" "run tools/art/build.sh first"
require_file "${OUT}/boot/arm64/boot.art" "run tools/art/bootimage.sh first"
require_file "${OUT}/boot/arm64/boot.oat" "run tools/art/bootimage.sh first"
require_file "${QEMU}" "missing qemu-aarch64 in ${TOOLS}"
require_file "${OBJDUMP}" "missing aarch64-linux-gnu-objdump in ${TOOLS}"
require_file "${D8}" "missing d8 tool"
require_file "${PKG}/apex/com.android.runtime/bin/linker64" "missing unpacked package in ${PKG}"

if [[ -x "${JDK_BIN}/javac" && -x "${JDK_BIN}/java" ]]; then
	export PATH="${JDK_BIN}:${PATH}"
fi
command -v javac >/dev/null 2>&1 || fail "javac not found (expected JDK 21 in ${JDK_BIN} or PATH)"
command -v java >/dev/null 2>&1 || fail "java not found (expected JDK 21 in ${JDK_BIN} or PATH)"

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
BCP_HOST_LIST=()
for j in "${BCP_JARS[@]}"; do
	require_file "${PKG}${j}" "missing bootclasspath jar"
	BCP_HOST_LIST+=("${PKG}${j}")
done
BCP_HOST="$(IFS=:; echo "${BCP_HOST_LIST[*]}")"

mkdir -p "${WORK}/classes" "${WORK}/oat/arm64"

echo "=== [1/6] Compiling Hello.java -> Hello.jar -> Hello.odex ==="
rm -rf "${WORK}/classes"/* "${WORK}/Hello.jar" "${WORK}/oat/arm64"/Hello.*
javac --release 17 -d "${WORK}/classes" "${SCRIPT_DIR}/Hello.java"
"${D8}" --min-api 35 --output "${WORK}/Hello.jar" "${WORK}/classes"/*.class

t_oat0="$(date +%s%3N)"
"${DEX2OAT}" \
	-j"${JOBS}" \
	--instruction-set=arm64 \
	--instruction-set-variant=cortex-a76 \
	--instruction-set-features=default \
	--compiler-filter=speed \
	--explicit-fault-checks \
	--boot-image="${OUT}/boot/boot.art" \
	--android-root="${PKG}/system" \
	--dex-file="${WORK}/Hello.jar" \
	--dex-location=/data/hello/Hello.jar \
	--oat-file="${WORK}/oat/arm64/Hello.odex" \
	--output-vdex="${WORK}/oat/arm64/Hello.vdex" \
	--no-generate-debug-info \
	--avoid-storing-invocation \
	--runtime-arg -Xgc:CMS \
	--runtime-arg -Xno-sig-chain \
	--runtime-arg "-Xbootclasspath:${BCP_HOST}" \
	--runtime-arg "-Xbootclasspath-locations:${BCP_LOCATIONS}"
t_oat1="$(date +%s%3N)"
echo "Hello.odex compiled in $((t_oat1 - t_oat0)) ms ($(stat -c%s "${WORK}/oat/arm64/Hello.odex") bytes)"

echo "=== [2/6] Verifying Hello.odex header, static instructions, and method table ==="
"${OATDUMP}" --oat-file="${WORK}/oat/arm64/Hello.odex" --dex-file="${WORK}/Hello.jar" --no-disassemble \
	> "${WORK}/hello.oatdump.txt" 2>/dev/null

grep -q '^explicit-fault-checks = true$' "${WORK}/hello.oatdump.txt" || fail "Hello.odex missing explicit-fault-checks = true"
grep -q '^concurrent-copying = false$' "${WORK}/hello.oatdump.txt" || fail "Hello.odex missing concurrent-copying = false"
grep -q '^compiler-filter = speed$' "${WORK}/hello.oatdump.txt" || fail "Hello.odex missing compiler-filter = speed"
grep -q '^-a53,crc,lse,fp16,dotprod,-sve$' "${WORK}/hello.oatdump.txt" || fail "Hello.odex unexpected ISA features"

static_pac="$(LD_LIBRARY_PATH="${TOOLS_LIB}" "${OBJDUMP}" -d -j .text "${WORK}/oat/arm64/Hello.odex" \
	| grep -Ec '\b(paciasp|autiasp|pacibsp|autibsp|paciaz|autiaz|pacibz|autibz|retaa|retab|bti|xpaclri)\b' || true)"
static_ldrzr="$(LD_LIBRARY_PATH="${TOOLS_LIB}" "${OBJDUMP}" -d -j .text "${WORK}/oat/arm64/Hello.odex" \
	| grep -Ec '\b(ldr|ldur|ldrb|ldrh)[[:space:]]+(wzr|xzr),' || true)"
(( static_pac == 0 )) || fail "Hello.odex contains ${static_pac} PAC/BTI instructions"
(( static_ldrzr == 0 )) || fail "Hello.odex contains ${static_ldrzr} ldr wzr/xzr instructions"
echo "Static OAT check OK: explicit-fault-checks=true, concurrent-copying=false, pac_bti=0, ldr_zr=0"

METHOD_ARGS="$(awk '
/^[[:space:]]+[0-9]+: .*Hello\./ {
	line = $0
	sub(/^[[:space:]]+[0-9]+: /, "", line)
	sub(/\(.*$/, "", line)
	n = split(line, a, " ")
	name = a[n]
}
/CODE: \(code_offset=/ {
	if (name != "") {
		match($0, /code_offset=(0x[0-9a-fA-F]+) size=([0-9]+)/, m)
		if (m[2] + 0 > 0) {
			printf ",method=%s:%s:%s", name, m[1], m[2]
		}
		name = ""
	}
}' "${WORK}/hello.oatdump.txt")"
[[ -n "${METHOD_ARGS}" ]] || fail "could not extract compiled Hello methods from oatdump"

if [[ -f "${PKG}/system/framework/arm64/boot.oat" ]]; then
	stock_hdr="$("${OATDUMP}" --header-only --oat-file="${PKG}/system/framework/arm64/boot.oat" 2>/dev/null || true)"
	stock_efc="$(awk '/^explicit-fault-checks =/{print $3}' <<< "${stock_hdr}")"
	stock_sbo="$(awk '/^shared-boot-oat =/{print $3}' <<< "${stock_hdr}")"
	stock_cc="$(awk '/^concurrent-copying =/{print $3}' <<< "${stock_hdr}")"
	echo "Stock package boot.oat check: concurrent-copying=${stock_cc:-absent}, explicit-fault-checks=${stock_efc:-absent}, shared-boot-oat=${stock_sbo:-absent}"
fi

echo "=== [3/6] Building QEMU TCG plugin oat_probe.so ==="
PLUGIN_HDR="${WORK}/qemu-plugin.h"
if [[ ! -s "${PLUGIN_HDR}" ]]; then
	for cand in \
		"${REPO_ROOT}/build-access/qemu-plugin.h" \
		"${REPO_ROOT}/build-access/qemu-plugin.h"
	do
		if [[ -s "${cand}" ]]; then
			cp "${cand}" "${PLUGIN_HDR}"
			break
		fi
	done
fi
if [[ ! -s "${PLUGIN_HDR}" ]]; then
	qemu_ver="$(LD_LIBRARY_PATH="${TOOLS_LIB}" "${QEMU}" --version | sed -n '1s/.*version //p')"
	curl -fsS -A fetch -o "${PLUGIN_HDR}" \
		"https://gitlab.com/qemu-project/qemu/-/raw/v${qemu_ver}/include/plugins/qemu-plugin.h"
fi
if [[ ! -f "${WORK}/oat_probe.so" || "${SCRIPT_DIR}/oat_probe.c" -nt "${WORK}/oat_probe.so" ]]; then
	cc -std=c11 -shared -fPIC -O2 -Wall -Wextra -Werror -Wno-unused-parameter \
		-I"${WORK}" $(pkg-config --cflags glib-2.0) \
		-o "${WORK}/oat_probe.so" "${SCRIPT_DIR}/oat_probe.c"
fi

echo "=== [4/6] Preparing read-only-safe overlay sysroot in ${ROOT} ==="
rm -rf "${ROOT}"
mkdir -p "${ROOT}/system/bin" "${ROOT}/apex/com.android.art/bin" "${ROOT}/apex/com.android.art/lib64" \
	"${ROOT}/data/dalvik-cache" "${ROOT}/data/local/tmp" "${ROOT}/linkerconfig"

for top in product system_ext vendor; do
	if [[ -e "${PKG}/${top}" ]]; then
		ln -s "${PKG}/${top}" "${ROOT}/${top}"
	fi
done

for entry in "${PKG}/system"/*; do
	base="$(basename "${entry}")"
	if [[ "${base}" != "bin" ]]; then
		ln -s "${entry}" "${ROOT}/system/${base}"
	fi
done
for entry in "${PKG}/system/bin"/*; do
	base="$(basename "${entry}")"
	if [[ "${base}" != "linker64" && "${base}" != "sh" ]]; then
		ln -s "${entry}" "${ROOT}/system/bin/${base}"
	fi
done
# Relative link keeps /system/bin/linker64 resolvable inside qemu-aarch64 -L "${ROOT}".
ln -s "../../apex/com.android.runtime/bin/linker64" "${ROOT}/system/bin/linker64"
# Copy sh inside ${ROOT} so linker64 matches dir.art = ${ROOT} for the signal control.
install -m 0755 "${PKG}/system/bin/sh" "${ROOT}/system/bin/sh"

for entry in "${PKG}/apex"/*; do
	base="$(basename "${entry}")"
	if [[ "${base}" != "com.android.art" ]]; then
		ln -s "${entry}" "${ROOT}/apex/${base}"
	fi
done

install -m 0755 "${OUT}/arm64/bin/dalvikvm64" "${ROOT}/apex/com.android.art/bin/dalvikvm64"
install -m 0755 "${OUT}/arm64/bin/dex2oat64" "${ROOT}/apex/com.android.art/bin/dex2oat64"
ln -s "${PKG}/apex/com.android.art/javalib" "${ROOT}/apex/com.android.art/javalib"
for entry in "${PKG}/apex/com.android.art/lib64"/*; do
	ln -s "${entry}" "${ROOT}/apex/com.android.art/lib64/$(basename "${entry}")"
done
for lib in "${OUT}/arm64/lib64"/*.so; do
	ln -sf "${lib}" "${ROOT}/apex/com.android.art/lib64/$(basename "${lib}")"
done

ln -s "${OUT}/boot" "${ROOT}/data/boot"
ln -s "${WORK}" "${ROOT}/data/hello"

APEX_EXTRA=""
for d in "${PKG}/apex"/*/lib64; do
	[[ -d "${d}" ]] || continue
	apex_name="$(basename "$(dirname "${d}")")"
	case "${apex_name}" in
		com.android.art|com.android.runtime|com.android.media.swcodec)
			continue
			;;
	esac
	APEX_EXTRA="${APEX_EXTRA}:/apex/${apex_name}/lib64"
done

SEARCH_COMMON="/apex/com.android.art/lib64:/apex/com.android.runtime/lib64/bionic:/system/lib64${APEX_EXTRA}:/system_ext/lib64:/product/lib64:/vendor/lib64"
SEARCH_SYSTEM="/system/lib64:/apex/com.android.art/lib64:/apex/com.android.runtime/lib64/bionic${APEX_EXTRA}:/system_ext/lib64:/product/lib64:/vendor/lib64"
SEARCH_I18N="/apex/com.android.i18n/lib64:${SEARCH_SYSTEM}"
SEARCH_CONSCRYPT="/apex/com.android.conscrypt/lib64:${SEARCH_SYSTEM}"

cat > "${ROOT}/linkerconfig/ld.config.txt" <<EOF
dir.art = ${ROOT}
[art]
additional.namespaces = system,com_android_art,com_android_i18n,com_android_conscrypt
namespace.default.isolated = false
namespace.default.visible = true
namespace.default.search.paths = ${SEARCH_COMMON}
namespace.default.links = system,com_android_art,com_android_i18n,com_android_conscrypt
namespace.default.link.system.allow_all_shared_libs = true
namespace.default.link.com_android_art.allow_all_shared_libs = true
namespace.default.link.com_android_i18n.allow_all_shared_libs = true
namespace.default.link.com_android_conscrypt.allow_all_shared_libs = true
namespace.system.isolated = false
namespace.system.visible = true
namespace.system.search.paths = ${SEARCH_SYSTEM}
namespace.system.links = default
namespace.system.link.default.allow_all_shared_libs = true
namespace.com_android_art.isolated = false
namespace.com_android_art.visible = true
namespace.com_android_art.search.paths = ${SEARCH_COMMON}
namespace.com_android_art.links = default,system
namespace.com_android_art.link.default.allow_all_shared_libs = true
namespace.com_android_art.link.system.allow_all_shared_libs = true
namespace.com_android_i18n.isolated = false
namespace.com_android_i18n.visible = true
namespace.com_android_i18n.search.paths = ${SEARCH_I18N}
namespace.com_android_i18n.links = default,system
namespace.com_android_i18n.link.default.allow_all_shared_libs = true
namespace.com_android_i18n.link.system.allow_all_shared_libs = true
namespace.com_android_conscrypt.isolated = false
namespace.com_android_conscrypt.visible = true
namespace.com_android_conscrypt.search.paths = ${SEARCH_CONSCRYPT}
namespace.com_android_conscrypt.links = default,system
namespace.com_android_conscrypt.link.default.allow_all_shared_libs = true
namespace.com_android_conscrypt.link.system.allow_all_shared_libs = true
EOF

echo "=== [5/6] Positive control for QEMU signal tracing ==="
rm -f "${WORK}/ctrl-sig.log" "${WORK}/ctrl-probe.out"
LD_LIBRARY_PATH="${TOOLS_LIB}" "${QEMU}" -cpu cortex-a78ae -L "${ROOT}" \
	-plugin "${WORK}/oat_probe.so,app=Hello.odex,boot=boot.oat,out=${WORK}/ctrl-probe.out" \
	-d "${SIG_TRACE}" -D "${WORK}/ctrl-sig.log" \
	"${ROOT}/system/bin/sh" -c 'hit=0; trap "hit=1" USR1; kill -USR1 $$; [ "$hit" = 1 ]'
ctrl_sig_lines="$(wc -l < "${WORK}/ctrl-sig.log")"
ctrl_sigret="$(awk '/^OAT_PROBE_CHECKS/{for(i=1;i<=NF;i++) if($i ~ /^sigreturn_calls=/) {sub(/^sigreturn_calls=/,"",$i); print $i}}' "${WORK}/ctrl-probe.out")"
(( ctrl_sig_lines > 0 )) || fail "signal-trace positive control logged 0 events"
(( ${ctrl_sigret:-0} > 0 )) || fail "plugin sigreturn positive control logged 0 calls"
echo "Positive signal control OK: trace_events=${ctrl_sig_lines}, sigreturn_calls=${ctrl_sigret}"

echo "=== [6/6] Running Hello AOT under qemu-aarch64 with oat_probe + signal trace ==="
rm -f "${WORK}/hello.stdout" "${WORK}/hello.stderr" "${WORK}/probe.out" "${WORK}/sig.log"
t_run0="$(date +%s%3N)"
LD_LIBRARY_PATH="${TOOLS_LIB}" "${QEMU}" -cpu cortex-a78ae -L "${ROOT}" \
	-E "ANDROID_ROOT=/system" \
	-E "ANDROID_DATA=/data" \
	-E "ANDROID_ART_ROOT=/apex/com.android.art" \
	-E "ANDROID_I18N_ROOT=/apex/com.android.i18n" \
	-E "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata" \
	-E "BOOTCLASSPATH=${BCP_LOCATIONS}" \
	-plugin "${WORK}/oat_probe.so,app=Hello.odex,boot=boot.oat,out=${WORK}/probe.out${METHOD_ARGS}" \
	-d "${SIG_TRACE}" -D "${WORK}/sig.log" \
	"${ROOT}/apex/com.android.art/bin/dalvikvm64" \
		-Xbootclasspath:"${BCP_LOCATIONS}" \
		-Ximage:/data/boot/boot.art \
		-Xusejit:false \
		-Xgc:CMS \
		-Xnoimage-dex2oat \
		-cp /data/hello/Hello.jar \
		Hello \
	> "${WORK}/hello.stdout" 2> "${WORK}/hello.stderr"
t_run1="$(date +%s%3N)"

cat "${WORK}/hello.stdout"
echo "--- oat_probe report ---"
cat "${WORK}/probe.out"

grep -qx 'HELLO_OK sum=1511632' "${WORK}/hello.stdout" || fail "missing HELLO_OK sum=1511632"
grep -qx 'NPE_OK count=3' "${WORK}/hello.stdout" || fail "missing NPE_OK count=3"
grep -qx 'AIOOBE_OK count=2' "${WORK}/hello.stdout" || fail "missing AIOOBE_OK count=2"
soe_depth="$(sed -n 's/^SOE_OK depth=\([0-9][0-9]*\)$/\1/p' "${WORK}/hello.stdout")"
(( ${soe_depth:-0} >= 50 )) || fail "missing or shallow SOE_OK depth (got: ${soe_depth:-none})"
grep -qx 'GC_OK acc=8164' "${WORK}/hello.stdout" || fail "missing GC_OK acc=8164"
grep -qx 'ALL_OK' "${WORK}/hello.stdout" || fail "missing ALL_OK"

sig_lines="$(wc -l < "${WORK}/sig.log")"
if (( sig_lines != 0 )); then
	cat "${WORK}/sig.log" >&2
	fail "expected 0 guest signals, saw ${sig_lines} trace lines"
fi

probe_val() {
	local key="$1"
	awk -v k="${key}=" '{for(i=1;i<=NF;i++) if(index($i, k)==1) {print substr($i, length(k)+1); exit}}' "${WORK}/probe.out"
}

method_entries() {
	local m="$1"
	awk -v m="name=${m}" '$1=="OAT_PROBE_METHOD" && $2==m {
		for(i=1;i<=NF;i++) if(index($i, "entries=")==1) {print substr($i, 9); exit}
	}' "${WORK}/probe.out"
}

app_maps="$(probe_val app_maps)"
boot_maps="$(probe_val boot_maps)"
app_insns="$(probe_val app_insns)"
boot_insns="$(probe_val boot_insns)"
oat_pac="$(probe_val oat_pac_insns)"
oat_ldrzr="$(probe_val oat_ldr_zr_insns)"
oat_tag_b4="$(probe_val oat_tagged_b4)"
oat_tag_other="$(probe_val oat_tagged_other)"
sigret="$(probe_val sigreturn_calls)"
discon_exc="$(probe_val discon_exceptions)"
discon_int="$(probe_val discon_interrupts)"

(( ${app_maps:-0} >= 1 )) || fail "Hello.odex was not mapped (app_maps=${app_maps:-0})"
(( ${boot_maps:-0} >= 1 )) || fail "boot.oat was not mapped (boot_maps=${boot_maps:-0})"
(( ${app_insns:-0} >= 100000 )) || fail "too few AOT instructions in Hello.odex (app_insns=${app_insns:-0})"
(( ${boot_insns:-0} >= 10000 )) || fail "too few AOT instructions in boot.oat (boot_insns=${boot_insns:-0})"
(( ${oat_pac:-1} == 0 )) || fail "executed ${oat_pac} PAC/BTI instructions in OAT code"
(( ${oat_ldrzr:-1} == 0 )) || fail "executed ${oat_ldrzr} ldr wzr/xzr instructions in OAT code"
(( ${oat_tag_other:-1} == 0 )) || fail "saw ${oat_tag_other} non-Scudo tagged-pointer accesses in OAT code"
(( ${sigret:-1} == 0 )) || fail "saw ${sigret} rt_sigreturn syscalls"
(( ${discon_exc:-1} == 0 )) || fail "saw ${discon_exc} vCPU exception discontinuities"
(( ${discon_int:-1} == 0 )) || fail "saw ${discon_int} vCPU interrupt discontinuities"

for req in \
	"Hello.main:1" \
	"Hello.recurse:10" \
	"Hello.testArrayRead:2" \
	"Hello.testGcAndLos:1" \
	"Hello.testNullField:1" \
	"Hello.testNullCall:1" \
	"Hello.testNullArrayLen:1"
do
	mname="${req%%:*}"
	mmin="${req##*:}"
	got="$(method_entries "${mname}")"
	(( ${got:-0} >= mmin )) || fail "expected >= ${mmin} AOT entries for ${mname}, got ${got:-0}"
done

echo "PASS: tests/art/hello.sh (${t_run1:+$((t_run1 - t_run0))} ms, app_insns=${app_insns}, boot_insns=${boot_insns}, signals=0, oat_pac=0, oat_ldr_zr=0, oat_tagged_other=0, stock_bionic_scudo_b4=${oat_tag_b4})"
