#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Runs a program of the unpacked package on the PC: its linker, its libc, its
# libraries, under qemu-aarch64 in a private root made of bind mounts. For tools
# that only read and write files (secilc, linkerconfig, vintf, linker64 --list),
# not for services: binder and the devices of the phone system are not there.
# Project maintainer: EreCore (Dean Schroeder)
#   package_program.sh [-v <vendor dir>] [-a <out dir>] [-l <linkerconfig dir>] [-m <module,module|all>] <program> [args]
# In the program's root: /system /system_ext /product from the package, /apex/<module> as chosen
# with -m, /vendor (-v, else empty), /out (-a) and /linkerconfig (-l, else empty) to write to.
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)
export NX2P_PACKAGE=${NX2P_PACKAGE:-$Q/external/package}
export NX2P_TOOLS=${NX2P_TOOLS:-$Q/external/toolchain/host/usr}
export V='' A='' L='' M=com.android.runtime,com.android.i18n,com.android.tzdata
while getopts v:a:l:m: x; do case $x in v) V=$(realpath "$OPTARG") ;; a) A=$(realpath "$OPTARG") ;;
  l) L=$(realpath "$OPTARG") ;; m) M=$OPTARG ;; *) exit 2 ;; esac; done
shift $((OPTIND - 1))
[ $# -gt 0 ] || { sed -n 3,12p "$0"; exit 2; }
[ -x "$NX2P_PACKAGE/system/bin/toybox" ] || { echo "no unpacked package in $NX2P_PACKAGE" >&2; exit 77; }
[ -x "$NX2P_TOOLS/bin/qemu-aarch64" ] || { echo "no qemu-aarch64 in $NX2P_TOOLS" >&2; exit 77; }
R=$(mktemp -d); export R; trap 'rmdir "$R"' EXIT
unshare -rm bash -ec '
mount -t tmpfs tmpfs "$R"
mkdir "$R"/{system,system_ext,product,vendor,apex,out,linkerconfig,usr,proc,dev,tmp,data,odm,metadata,qemu}
for d in system system_ext product; do mount --rbind "$NX2P_PACKAGE/$d" "$R/$d"; done
[ "$M" != all ] || M=$(cd "$NX2P_PACKAGE/apex"; ls | paste -sd,)
for m in ${M//,/ }; do mkdir "$R/apex/$m"; mount --bind "$NX2P_PACKAGE/apex/$m" "$R/apex/$m"; done
{ echo "<?xml version=\"1.0\" encoding=\"utf-8\"?>"; echo "<apex-info-list>"
  for m in ${M//,/ }; do awk -F"\t" -v m="$m" "\$1 == m { p = \$3 ~ /^.system_ext/ ? \"SYSTEM_EXT\" : \"SYSTEM\"; printf \"    <apex-info moduleName=\\\"%s\\\" modulePath=\\\"%s\\\" preinstalledModulePath=\\\"%s\\\" versionCode=\\\"%s\\\" versionName=\\\"\\\" isFactory=\\\"true\\\" isActive=\\\"true\\\" lastUpdateMillis=\\\"0\\\" provideSharedApexLibs=\\\"false\\\" partition=\\\"%s\\\">\n    </apex-info>\n\", m, \$3, \$3, \$2, p }" "$NX2P_PACKAGE/apex.tsv"; done
  echo "</apex-info-list>"; } > "$R/apex/apex-info-list.xml"
[ -z "$V" ] || mount --bind "$V" "$R/vendor"
[ -z "$A" ] || mount --bind "$A" "$R/out"
[ -z "$L" ] || mount --bind "$L" "$R/linkerconfig"
[ -n "$L" ] || echo "# empty" > "$R/linkerconfig/ld.config.txt"
mount --rbind /usr "$R/usr"; mount --bind "$NX2P_TOOLS" "$R/qemu"
mount --rbind /proc "$R/proc"; mount --rbind /dev "$R/dev"
ln -s /system/etc "$R/etc"; ln -s /system/bin "$R/bin"
chroot "$R" /usr/lib/ld-linux-x86-64.so.2 --library-path /qemu/lib:/usr/lib /qemu/bin/qemu-aarch64 -cpu cortex-a78ae \
  -E ANDROID_ROOT=/system -E ANDROID_DATA=/data -E ANDROID_ART_ROOT=/apex/com.android.art \
  -E ANDROID_I18N_ROOT=/apex/com.android.i18n -E ANDROID_TZDATA_ROOT=/apex/com.android.tzdata "$@"
' package_program "$@"
