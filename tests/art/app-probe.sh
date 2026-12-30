#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Step 8 probe: boot real init via nx2start -i on disk-app and run
# app_process64 with Hello, ZygoteInit, or SystemServer (no workarounds).
# Project maintainer: EreCore (Dean Schroeder)
#   tests/art/app-probe.sh <hello|zygote|system_server> [seconds]

set -euo pipefail

MODE="${1:-hello}"
SECS="${2:-35}"
case "${MODE}" in
	hello|zygote|system_server) ;;
	*) echo "usage: $0 <hello|zygote|system_server> [seconds]" >&2; exit 2 ;;
esac

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

PKG="${NX2P_PACKAGE:-${REPO_ROOT}/external/package}"
ART_OUT="${REPO_ROOT}/build-art/out"
HELLO_DIR="${REPO_ROOT}/build-art/test-hello"
BIONIC="${REPO_ROOT}/build-art/bionic"
OVERLAY="${REPO_ROOT}/build-art/overlay-app"
DISK="${REPO_ROOT}/build-art/disk-app"
RUN_DIR="${REPO_ROOT}/build-art/run-app-${MODE}"

CPU_REQ="${CPU:-cortex-a78ae}"
CPU_QEMU="${CPU_REQ}"
if [[ "${CPU_QEMU}" == "signed" ]]; then
	CPU_QEMU="max,pauth-impdef=on,sve=off,sme=off"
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
	/apex/com.android.conscrypt/javalib/conscrypt.jar
	/apex/com.android.conscrypt/javalib/framework-conscrypt-nsc.jar
	/apex/com.android.configinfrastructure/javalib/framework-configinfrastructure.jar
	/apex/com.android.os.statsd/javalib/framework-statsd.jar
	/apex/com.android.sdkext/javalib/framework-sdkextensions.jar
	/apex/com.android.tethering/javalib/framework-connectivity.jar
	/apex/com.android.tethering/javalib/framework-connectivity-t.jar
	/apex/com.android.tethering/javalib/framework-connectivity-b.jar
	/apex/com.android.tethering/javalib/framework-tethering.jar
)
BCP_LOCATIONS="$(IFS=:; echo "${BCP_JARS[*]}")"
SSCP="/system/framework/com.android.location.provider.jar:/system/framework/services.jar:/system/framework/org.lineageos.platform.jar"

# Ensure vendor binaries (nx2start) and precompiled_sepolicy exist.
if [[ ! -x "${BIONIC}/vendor/bin/nx2start" ]]; then
	mkdir -p "${BIONIC}"
	JOBS="${JOBS:-8}" "${REPO_ROOT}/tools/bionic/services.sh" "${BIONIC}" \
		> "${BIONIC}/services.log" 2>&1 || { tail -30 "${BIONIC}/services.log" >&2; exit 1; }
fi
if [[ ! -f "${BIONIC}/selinux/precompiled_sepolicy" ]]; then
	mkdir -p "${BIONIC}/selinux"
	python3 "${REPO_ROOT}/os/init/policy/build.py" "${BIONIC}/selinux" --package "${PKG}" \
		> "${BIONIC}/policy.log" 2>&1 || { tail -30 "${BIONIC}/policy.log" >&2; exit 1; }
fi

build_disk() {
	rm -rf "${OVERLAY}"
	mkdir -p \
		"${OVERLAY}/apex/com.android.art/bin" \
		"${OVERLAY}/apex/com.android.art/lib64" \
		"${OVERLAY}/system/framework/arm64" \
		"${OVERLAY}/data/hello/oat/arm64" \
		"${OVERLAY}/system/etc/init/hw" \
		"${OVERLAY}/vendor/etc/selinux"

	cp -a "${BIONIC}/vendor"/. "${OVERLAY}/vendor/"
	cp "${REPO_ROOT}"/os/init/vendor/etc/{cgroups.json,task_profiles.json,ueventd.rc} "${OVERLAY}/vendor/etc/"
	cp -a "${BIONIC}/selinux"/. "${OVERLAY}/vendor/etc/selinux/"

	install -m 0755 "${ART_OUT}/arm64/bin/dalvikvm64" "${OVERLAY}/apex/com.android.art/bin/dalvikvm64"
	install -m 0755 "${ART_OUT}/arm64/bin/dex2oat64" "${OVERLAY}/apex/com.android.art/bin/dex2oat64"
	for lib in "${ART_OUT}/arm64/lib64"/*.so; do
		install -m 0644 "${lib}" "${OVERLAY}/apex/com.android.art/lib64/$(basename "${lib}")"
	done

	install -m 0644 "${ART_OUT}/boot/arm64/boot.art" "${OVERLAY}/system/framework/arm64/boot.art"
	install -m 0644 "${ART_OUT}/boot/arm64/boot.oat" "${OVERLAY}/system/framework/arm64/boot.oat"
	install -m 0644 "${ART_OUT}/boot/arm64/boot.vdex" "${OVERLAY}/system/framework/arm64/boot.vdex"

	install -m 0644 "${HELLO_DIR}/Hello.jar" "${OVERLAY}/data/hello/Hello.jar"
	install -m 0644 "${HELLO_DIR}/oat/arm64/Hello.odex" "${OVERLAY}/data/hello/oat/arm64/Hello.odex"
	install -m 0644 "${HELLO_DIR}/oat/arm64/Hello.vdex" "${OVERLAY}/data/hello/oat/arm64/Hello.vdex"

	cat > "${OVERLAY}/data/hello/run-app-hello.sh" <<EOF
#!/system/bin/sh
export CLASSPATH=/data/hello/Hello.jar
echo "<5>nx2art: starting app_process64 Hello" > /dev/kmsg
/system/bin/app_process64 -cp /data/hello/Hello.jar -Ximage:/system/framework/boot.art -Xusejit:false -Xjitmaxsize:1500m -Xgc:CMS -Xnoimage-dex2oat /data/hello Hello > /data/hello/app.out 2>&1
rc=\$?
while IFS= read -r line; do
	echo "<5>nx2art: OUT: \$line" > /dev/kmsg
	printf 'I/APP_OUT (    0): %s\n' "\$line" > /mnt/nx2/log
done < /data/hello/app.out
echo "<5>nx2art: app_process64 Hello exited rc=\$rc" > /dev/kmsg
/system/bin/logcat -b main,system,crash -d -v brief > /mnt/nx2/log 2>&1 || true
exit \$rc
EOF
	chmod 0755 "${OVERLAY}/data/hello/run-app-hello.sh"

	cat > "${OVERLAY}/data/hello/run-app-sysserver.sh" <<EOF
#!/system/bin/sh
export CLASSPATH=${SSCP}
echo "<5>nx2art: starting app_process64 SystemServer" > /dev/kmsg
/system/bin/app_process64 -cp ${SSCP} -Ximage:/system/framework/boot.art -Xusejit:false -Xjitmaxsize:1500m -Xgc:CMS -Xnoimage-dex2oat /system/bin com.android.server.SystemServer > /data/hello/ss.out 2>&1
rc=\$?
while IFS= read -r line; do
	echo "<5>nx2art: SSOUT: \$line" > /dev/kmsg
	printf 'I/SS_OUT  (    0): %s\n' "\$line" > /mnt/nx2/log
done < /data/hello/ss.out
echo "<5>nx2art: app_process64 SystemServer exited rc=\$rc" > /dev/kmsg
/system/bin/logcat -b main,system,crash -d -v brief > /mnt/nx2/log 2>&1 || true
exit \$rc
EOF
	chmod 0755 "${OVERLAY}/data/hello/run-app-sysserver.sh"

	cat > "${OVERLAY}/system/etc/init/hw/nx2-art-probe.rc" <<EOF
import /init.environ.rc
import /mnt/nx2/module.rc
import /system/etc/init/logd.rc
import /system/etc/init/servicemanager.rc

on early-init
    setrlimit nice 40 40
    setrlimit nofile 32768 524288
    setrlimit memlock 65536 65536

    export BOOTCLASSPATH ${BCP_LOCATIONS}
    export SYSTEMSERVERCLASSPATH ${SSCP}

    mkdir /linkerconfig/bootstrap 0755
    mkdir /linkerconfig/default 0755
    write /linkerconfig/bootstrap/ld.config.txt \#
    write /linkerconfig/default/ld.config.txt \#
    chmod 644 /linkerconfig/bootstrap/ld.config.txt
    chmod 644 /linkerconfig/default/ld.config.txt
    mount none /linkerconfig/bootstrap /linkerconfig bind rec

    start ueventd

on init
    symlink /proc/self/fd /dev/fd
    symlink /proc/self/fd/0 /dev/stdin
    symlink /proc/self/fd/1 /dev/stdout
    symlink /proc/self/fd/2 /dev/stderr

    mkdir /dev/binderfs
    mount binder binder /dev/binderfs stats=global
    chmod 0755 /dev/binderfs
    symlink /dev/binderfs/binder /dev/binder
    symlink /dev/binderfs/hwbinder /dev/hwbinder
    symlink /dev/binderfs/vndbinder /dev/vndbinder
    chmod 0666 /dev/binderfs/hwbinder
    chmod 0666 /dev/binderfs/binder
    chmod 0666 /dev/binderfs/vndbinder

    write /proc/sys/net/unix/max_dgram_qlen 2400

    # Override /system/build.prop dalvik.vm.usejit=true (no JIT on Switch 2)
    setprop dalvik.vm.usejit false
    setprop dalvik.vm.jitmaxsize 1500m
    setprop dalvik.vm.gctype CMS
    setprop dalvik.vm.backgroundgctype CMS
    setprop dalvik.vm.boot-image /system/framework/boot.art

    mkdir /data/dalvik-cache 0771 root system
    mkdir /data/dalvik-cache/arm64 0711 root system
    mkdir /data/system 0775 system system
    mkdir /data/misc 01771 system misc

    start logd
    start nx2-logcat
    start servicemanager
    write /dev/kmsg "<5>nx2art: init started logd + servicemanager"

on property:servicemanager.ready=true && property:ro.nx2.art_probe=hello
    write /dev/kmsg "<5>nx2art: triggering probe_hello"
    start probe_hello

on property:servicemanager.ready=true && property:ro.nx2.art_probe=zygote
    write /dev/kmsg "<5>nx2art: triggering probe_zygote"
    start probe_zygote

on property:servicemanager.ready=true && property:ro.nx2.art_probe=system_server
    write /dev/kmsg "<5>nx2art: triggering probe_sysserver"
    start probe_sysserver

service ueventd /system/bin/ueventd
    class core
    critical
    seclabel u:r:ueventd:s0
    user root
    shutdown critical

service nx2-logcat /system/bin/logcat -b main,system,crash -v brief -f /mnt/nx2/log
    user root
    group root log
    seclabel u:r:logpersist:s0
    disabled
    restart_period 1

service probe_hello /system/bin/sh /data/hello/run-app-hello.sh
    user root
    group root
    seclabel u:r:su:s0
    oneshot
    disabled

service probe_zygote /system/bin/app_process64 -Xzygote -Ximage:/system/framework/boot.art -Xusejit:false -Xjitmaxsize:1500m -Xgc:CMS -Xnoimage-dex2oat /system/bin --zygote --start-system-server --socket-name=zygote
    user root
    group root readproc reserved_disk
    socket zygote stream 660 root system
    socket usap_pool_primary stream 660 root system
    seclabel u:r:zygote:s0
    stdio_to_kmsg
    oneshot
    disabled

on property:init.svc.probe_zygote=stopped
    write /dev/kmsg "<5>nx2art: probe_zygote stopped, dumping logcat"
    start dump_logcat

service dump_logcat /system/bin/sh -c "/system/bin/logcat -b main,system,crash -d -v brief > /mnt/nx2/log 2>&1"
    user root
    group root log
    seclabel u:r:su:s0
    oneshot
    disabled

service probe_sysserver /system/bin/sh /data/hello/run-app-sysserver.sh
    user root
    group root system
    seclabel u:r:system_server:s0
    oneshot
    disabled
EOF

	cat > "${OVERLAY}/rights.txt" <<EOF
/apex/com.android.art/bin/dalvikvm64 0755 0 2000 u:object_r:system_file:s0
/apex/com.android.art/bin/dex2oat64 0755 0 2000 u:object_r:dex2oat_exec:s0
/system/etc/init/hw/nx2-art-probe.rc 0644 0 0 u:object_r:system_file:s0
/system/framework/arm64 0755 0 0 u:object_r:system_file:s0
/system/framework/arm64/boot.art 0644 0 0 u:object_r:system_file:s0
/system/framework/arm64/boot.oat 0644 0 0 u:object_r:system_file:s0
/system/framework/arm64/boot.vdex 0644 0 0 u:object_r:system_file:s0
/data/hello 0755 0 0 u:object_r:system_data_file:s0
/data/hello/Hello.jar 0644 0 0 u:object_r:system_data_file:s0
/data/hello/run-app-hello.sh 0755 0 0 u:object_r:system_data_file:s0
/data/hello/run-app-sysserver.sh 0755 0 0 u:object_r:system_data_file:s0
/data/hello/oat 0755 0 0 u:object_r:system_data_file:s0
/data/hello/oat/arm64 0755 0 0 u:object_r:system_data_file:s0
/data/hello/oat/arm64/Hello.odex 0644 0 0 u:object_r:system_data_file:s0
/data/hello/oat/arm64/Hello.vdex 0644 0 0 u:object_r:system_data_file:s0
EOF
	for lib in "${ART_OUT}/arm64/lib64"/*.so; do
		printf '/apex/com.android.art/lib64/%s 0644 1000 1000 u:object_r:system_lib_file:s0\n' \
			"$(basename "${lib}")" >> "${OVERLAY}/rights.txt"
	done

	python3 -I "${REPO_ROOT}/tools/disk/disk.py" "${PKG}" \
		"${REPO_ROOT}/os/art/disk-app.txt" "${DISK}" --over "${OVERLAY}"
}

DISK_STAMP="${DISK}/stamp"
NEED_DISK=0
if [[ "${NEW:-0}" == "1" || ! -f "${DISK}/root.000" || ! -f "${DISK_STAMP}" ]]; then
	NEED_DISK=1
else
	for dep in \
		"${REPO_ROOT}/os/art/disk-app.txt" \
		"${ART_OUT}/arm64/lib64/libart.so" \
		"${ART_OUT}/boot/arm64/boot.art" \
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
	echo "=== Building disk-app in ${DISK} ==="
	build_disk
	touch "${DISK_STAMP}"
fi

echo "=== Running step 8 probe: ${MODE} (${SECS}s, CPU=${CPU_REQ}) ==="
rm -rf "${RUN_DIR}"
mkdir -p "${RUN_DIR}"
OUT="${RUN_DIR}/out.txt"
ERR="${RUN_DIR}/err.txt"

rc=0
NX2RUN_KERNEL_MB=512 \
NX2RUN_KERNEL_ARGS="androidboot.hardware=nx2 androidboot.selinux=permissive androidboot.init_rc=/system/etc/init/hw/nx2-art-probe.rc" \
WORK="${RUN_DIR}/sim" CPU="${CPU_QEMU}" LIMIT="$(( SECS + 60 ))" \
	"${REPO_ROOT}/tools/disk/sim_run.sh" "${DISK}" \
	/vendor/bin/nx2start -i -t "${SECS}" \
	-p "ro.nx2.art_probe=${MODE}" \
	-p "ro.product.cpu.abilist=arm64-v8a" \
	-p "ro.product.cpu.abilist64=arm64-v8a" \
	-p "ro.dalvik.vm.enable_uffd_gc=false" \
	-p "dalvik.vm.boot-image=/system/framework/boot.art" \
	-p "dalvik.vm.usejit=false" \
	-p "dalvik.vm.gctype=CMS" \
	-p "dalvik.vm.backgroundgctype=CMS" \
	-p "dalvik.vm.heapstartsize=8m" \
	-p "dalvik.vm.heapsize=128m" \
	> "${OUT}" 2> "${ERR}" || rc=$?

echo "=== simlauf rc=${rc} ==="
echo "=== nx2start / logcat output ==="
cat "${OUT}"
echo "=== stderr ==="
cat "${ERR}"
LOG="$(ls "${RUN_DIR}/sim"/NX2Diagnostics/NX2Phone/run-*/master.log 2>/dev/null | tail -1 || true)"
if [[ -n "${LOG}" ]]; then
	echo "=== master.log nx2art / init / crash / app_process ==="
	grep -E 'nx2art:|init:|CRASH|FATAL|\[9010\]|app_process|zygote|system_server|probe_|nx2run end' "${LOG}" | tail -80 || true
fi
exit "${rc}"
