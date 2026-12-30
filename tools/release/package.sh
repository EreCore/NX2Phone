#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds NX2Phone and NX2Phone Dev with their disk from what is committed, and stores them the way they belong on the
# memory card. Project maintainer: EreCore (Dean Schroeder)
#   tools/release/package.sh [target folder, default releases/]
# DISK=<folder of an earlier package>: takes its disk with the first start instead of making it anew (15 minutes).
#   Only if nothing has changed since then that is on it or makes it.
# SAME_DISK=1: something has changed, but it was looked at and compared: the disk would be the same.
{   # The brace makes bash read everything before it begins: so the file may change meanwhile.
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); R=${1:-$Q/releases}; programs="NX2Phone NX2Phone-Dev"
on_disk=(guest os tools/disk tools/art tools/bionic rt/elf kernel/patches)   # what is on the disk or makes it
fail() { echo "$1" >&2; exit 1; }
quiet() { local log=$1; shift; "$@" > "$log" 2>&1 || { tail -30 "$log" >&2; exit 1; }; }
cd "$Q"
[ -z "$(git status --porcelain)" ] || { git status --short >&2; fail "There are changes that are not committed, nothing is delivered from that."; }
[ "$(cat kernel-tree/state)" = "$(tools/kernel/kernel.sh want)" ] || fail "kernel-tree does not fit kernel/patches: first tools/kernel/kernel.sh build"
v=$(cat VERSION) c=$(git rev-parse --short=8 HEAD); z=$R/$v-$c
mkdir -p "$R"; export TMPDIR=$R JOBS=${JOBS:-8}   # the disk is too large for /tmp
b=$(mktemp -d); trap 'rm -rf "$b"' EXIT

# Fresh clone, fresh build: the package has exactly this commit and nothing from the work folder. Only the kernel and the
# Java runtime come finished from it, the state of the kernel is checked above.
git clone -q --no-hardlinks "$Q" "$b/q"
for l in kernel-tree external build-art; do ln -s "$(realpath "$Q/$l")" "$b/q/$l"; done
"$b/q/tools/build/build.sh" switch2 NX2Phone_nro NX2Phone-Dev_nro > "$b/switch2.log" 2>&1 & p=$!
mkdir "$b/disk"
if [ -n "${DISK:-}" ]; then
  P=$(realpath "$DISK"); old=${P##*-}
  [ -n "${SAME_DISK:-}" ] || git diff --quiet "$old" HEAD -- "${on_disk[@]}" ||
    { git diff --stat "$old" HEAD -- "${on_disk[@]}" >&2; fail "Since $old something has changed that is on the disk."; }
  (cd "$P" && sha256sum -c --quiet SHA256SUMS) || fail "$P is damaged"
  cp --reflink=auto "$P"/SD/switch/NX2Phone-Dev/disk/* "$b/disk/"
else
  mkdir -p "$b/q/build-bionic" "$b/q/build-package"
  quiet "$b/disk.log" "$b/q/tools/disk/phone_disk.sh" "$b/disk"
fi
wait $p || { tail -30 "$b/switch2.log" >&2; exit 1; }
if [ -z "${DISK:-}" ]; then   # the first start, on exactly this disk
  quiet "$b/sim.log" "$b/q/tools/build/build.sh" sim NX2Phone-Dev
  "$b/q/tools/disk/first_start.sh" "$b/q/build-sim/s3/NX2Phone-Dev" "$b/disk" || exit 1   # its log says everything
fi

rm -rf "$z"; mkdir -p "$z/symbols"
apps=${NX2P_APPS:-$Q/external/apps}
(cd "$apps" && sha256sum -c --quiet "$Q/tools/release/apps.sha256") || fail "$apps: the apps are missing or are others than in apps.sha256"
for n in $programs; do
  o=$b/q/build-switch2/s3/$n d=$z/SD/switch/$n t=$b/$n.txt; mkdir -p "$d/disk" "$d/apps"
  cp "$o.nro" "$d/$n.nro"; cp "$o.elf" "$o.map" "$z/symbols/"; strings -n 6 "$d/$n.nro" > "$t"
  for want in "Project maintainer: EreCore (Dean Schroeder)" "$v+$c" "sdmc:/NX2Diagnostics/NX2Phone"; do
    grep -qF "$want" "$t" || fail "$n: \"$want\" is missing"; done
  for not in "-dirty" "/home/$(id -un)" "NX2Diagnostics/NX2PC"; do
    ! grep -qF -- "$not" "$t" || fail "$n: contains \"$not\""; done
  # the system, the user's empty data, and what the start needs (kernel/pack.h, stage/animation.c)
  cp --reflink=auto "$b"/disk/*.[0-9][0-9][0-9] "$b"/disk/{start.pak,apps.pak,start.ani} "$d/disk/"
  # The app store and the browser, unchanged from f-droid.org. The first start installs them (stage/apps.c). Only these:
  # apps for testing go into no package.
  cp --reflink=auto "$apps/F-Droid.apk" tools/release/APPS.txt "$d/apps/"
  cp --reflink=auto "$apps"/org.mozilla.fennec_fdroid_*.apk "$d/apps/Fennec.apk"
  (cd "$d" && find . -type f ! -name manifest.sha256 -printf '%P\n' | sort | while read -r f; do
    printf '%s  %s  %s\n' "$(sha256sum "$f" | cut -d' ' -f1)" "$(stat -c %s "$f")" "$f"; done > manifest.sha256)
done
# The connection to the PC belongs only into the Dev version.
{ ! grep -qF bridge/key "$b/NX2Phone.txt" && grep -qF bridge/key "$b/NX2Phone-Dev.txt"; } || fail "The connection to the PC is not exactly in the Dev version"
sed "s/@BUILD@/$v+$c/; s/@DATE@/$(date +%F)/" tools/release/INSTRUCTIONS.txt > "$z/INSTRUCTIONS.txt"
(cd "$z" && find SD symbols -type f -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS)
ln -sfn "$(basename "$z")" "$R/current"
echo "$z"; find "$z/SD" -type f -printf '%P  %s bytes\n'
exit
}
