#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Test disk with the unchanged programs of the official package (WP26).
# Project maintainer: EreCore (Dean Schroeder)
#   build-disk.sh <folder of the unpacked package> <target folder> [guest programs of our own ...]
set -euo pipefail
package=$1 target=$2; shift 2
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$target"
t=$(mktemp -d "$target/.contents.XXXXXX"); trap 'chmod -R u+rwX "$t"; rm -rf "$t"' EXIT
take() { cp -a --reflink=auto "$@"; }
mkdir -p "$t"/{dev,proc,sys,tmp,run,mnt,root,data/local/tmp,data/misc,linkerconfig,metadata,odm,oem,vendor/lib64,vendor/etc,product/lib64,system_ext/lib64,apex,system,usr/bin}
take "$package"/system/{bin,lib64,etc,usr,build.prop} "$t/system/"
take "$package"/system_ext/lib64/. "$t/system_ext/lib64/"
take "$package"/product/lib64/. "$t/product/lib64/"
for a in runtime art i18n tzdata os.statsd media adbd conscrypt; do take "$package/apex/com.android.$a" "$t/apex/"; done
rm -rf "$t"/apex/*/{lib,javalib,priv-app,app}   # there is no 32 bit and no Java here
ln -s /system/bin "$t/bin"; ln -s /system/etc "$t/etc"
ln -s /system_ext "$t/system/system_ext"; ln -s /product "$t/system/product"; ln -s /vendor "$t/system/vendor"
for p in "$@"; do install -m 755 "$p" "$t/usr/bin/"; done
"$here/../../tools/images/disk.sh" "$t" "$target" root "${DISK_MIB:-768}"
