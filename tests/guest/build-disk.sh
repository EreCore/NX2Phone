#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Project maintainer: EreCore (Dean Schroeder)
#   build-disk.sh <target folder> <guest program or text file ...>   text files go to /etc/nx2phone
set -euo pipefail
target=$1; shift
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$t"/{dev,proc,sys,tmp,run,mnt,root,etc,usr/bin,usr/lib,var/tmp,data}
mkdir -p "$t"/{apex,bootstrap-apex,linkerconfig,metadata,second_stage_resources,debug_ramdisk,config,storage,odm,vendor,product,system,system_ext}   # S1 mounts the disk read-only
ln -s usr/bin "$t/bin"; ln -s usr/lib "$t/lib"
echo "root:x:0:0:root:/root:/usr/bin/sh" > "$t/etc/passwd"; echo "root:x:0:" > "$t/etc/group"
mkdir -p "$t/etc/nx2phone"
for p in "$@"; do case $p in *.txt) install -m 644 "$p" "$t/etc/nx2phone/" ;; *) install -m 755 "$p" "$t/usr/bin/" ;; esac; done
"$(dirname "$0")/../../tools/images/disk.sh" "$t" "$target" root 192
