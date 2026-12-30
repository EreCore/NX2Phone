#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Makes a disk for the simulator or the console out of a folder:
# ext4, everything belongs to root, in files of 1 GiB (FAT32).
# Project maintainer: EreCore (Dean Schroeder)
#   disk.sh <folder with the contents> <target folder> [name, default root] [size in MiB, default 256]
set -euo pipefail
contents=${1:?contents} target=${2:?target folder} name=${3:-root} mib=${4:-256}
mkdir -p "$target"
picture=$(mktemp "$target/.$name.XXXXXX")
trap 'rm -f "$picture"' EXIT
truncate -s "${mib}M" "$picture"
unshare -r mke2fs -q -t ext4 -b 4096 -L "$name" -E lazy_itable_init=0,lazy_journal_init=0 -d "$contents" "$picture"
e2fsck -fn "$picture" >/dev/null 2>&1 || { echo "e2fsck reports errors in $picture" >&2; exit 1; }
rm -f "$target/$name".[0-9][0-9][0-9]
split -b 1G -d -a 3 "$picture" "$target/$name."
echo "$target/$name.* ($mib MiB)"
