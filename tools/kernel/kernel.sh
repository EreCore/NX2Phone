#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Makes the kernel tree and builds it as a library. Project maintainer: EreCore (Dean Schroeder)
#   tools/kernel/kernel.sh tree     source tree from the commit and kernel/patches/
#   tools/kernel/kernel.sh build    configuration, lkl.o, headers (calls tree if needed)
#   tools/kernel/kernel.sh check    which options the kernel did not take over
#   tools/kernel/kernel.sh diff     print changes made in the tree as a patch
#   tools/kernel/kernel.sh want     id of the tree that belongs to this repo
# The tree is always made from the fixed commit (LKL on Linux 6.18), the collected fixes
# of the 6.18 series from kernel.org and the patches of this repo, never from a folder that lies
# somewhere on the disk. It is a small git repo: the state after the patches
# is the tag "patches", work done on top of it is shown by "kernel.sh diff".
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)
COMMIT=642b93a78e92460fa95bb9fab0c9ed9565f3173d
GIT_SOURCE=${NX2P_KERNEL_GIT:-$Q/external/linux}
K=${NX2P_KERNEL_TREE:-$Q/kernel-tree}
export PATH=${NX2P_TOOLS:-$Q/external/toolchain/host/usr/bin}:$PATH
JOBS=${JOBS:-8}
M=(make -C "$K/src" ARCH=lkl CROSS_COMPILE=aarch64-linux-gnu- O="$K/out")
# The kernel says who built it and when. That should not be the name of the computer, and the same state always gives the same.
export KBUILD_BUILD_USER=EreCore KBUILD_BUILD_HOST=NX2Phone
KBUILD_BUILD_TIMESTAMP=$(git -C "$Q" log -1 --format=%cI -- kernel/patches kernel/nx2linux.config kernel/nx2phone.config); export KBUILD_BUILD_TIMESTAMP
# The phone loads its network filters only from 6.18.9 on. The checksum is in sha256sums.asc on kernel.org.
STABLE=6.18.71 STABLE_SHA=60e6e4de75f61a06a1d41f095af1b250527e9648332f6b68134c1479905329a4
P=${NX2P_SOURCES:-$Q/external}/kernel/patch-$STABLE.xz
want() { { echo $COMMIT $STABLE; cat "$Q"/kernel/patches/*.patch "$Q"/kernel/*.config; } | sha256sum | cut -c1-16; }   # the options as well: otherwise a tree with old ones passes as fitting
tree() {
  if [ -f "$K/state" ] && [ "$(cat "$K/state")" = "$(want)" ]; then return; fi
  if [ -d "$K/src/.git" ] && [ -n "$(git -C "$K/src" status --porcelain | head -1)" ]; then
    echo "There are changes in the kernel tree, but the patches have changed." >&2
    echo "Save them first: tools/kernel/kernel.sh diff > new.patch, then delete $K/src." >&2
    exit 1
  fi
  rm -rf "$K/src"; mkdir -p "$K/src"
  git -C "$GIT_SOURCE" archive $COMMIT | tar x -C "$K/src"
  git -C "$K/src" init -q -b main
  git -C "$K/src" config user.name NX2Phone; git -C "$K/src" config user.email nx2phone@localhost
  git -C "$K/src" config core.autocrlf false; git -C "$K/src" config gc.auto 0
  git -C "$K/src" add -A -f; git -C "$K/src" commit -q -m "Linux $COMMIT"
  if [ ! -s "$P" ]; then mkdir -p "$(dirname "$P")"; curl -fsS -A fetch -o "$P" "https://cdn.kernel.org/pub/linux/kernel/v6.x/patch-$STABLE.xz"; fi
  echo "$STABLE_SHA  $P" | sha256sum -c --quiet || { echo "$P is not the file from kernel.org" >&2; exit 1; }
  # the addition to FireWire expects a line that the LKL state does not have; it is not built anyway
  xz -dc "$P" | git -C "$K/src" apply --index --whitespace=nowarn --exclude=drivers/firewire/Kconfig
  git -C "$K/src" commit -q -m "Linux $STABLE"
  for p in "$Q"/kernel/patches/*.patch; do
    git -C "$K/src" apply --index "$p" || { echo "the patch does not fit: $(basename "$p")" >&2; exit 1; }
    git -C "$K/src" commit -q -m "$(basename "$p")"
  done
  git -C "$K/src" tag -f patches >/dev/null
  want > "$K/state"
  echo "Kernel tree: $COMMIT, $STABLE and $(ls "$Q"/kernel/patches/*.patch | wc -l) patches"
}
check() {
  local n=0 l
  while IFS= read -r l; do case $l in
    CONFIG_*=n) grep -qE "^${l%%=*}=" "$K/out/.config" && { echo "not taken over: $l"; n=$((n+1)); } ;;
    CONFIG_*) grep -qxF "$l" "$K/out/.config" || { echo "not taken over: $l"; n=$((n+1)); } ;;
  esac; done < <(cat "$Q/kernel/nx2linux.config" "$Q/kernel/nx2phone.config" | awk -F= '/^CONFIG_/{a[$1]=$0} END{for(k in a) print a[k]}' | sort)
  echo "$n options not taken over"
}
build() {
  tree
  mkdir -p "$K/out"
  "${M[@]}" defconfig >/dev/null
  "$K/src/scripts/kconfig/merge_config.sh" -m -O "$K/out" "$K/out/.config" "$Q/kernel/nx2linux.config" "$Q/kernel/nx2phone.config" >/dev/null
  "${M[@]}" olddefconfig >/dev/null
  if ! "${M[@]}" -j"$JOBS" KCFLAGS="-fPIE -mcpu=cortex-a78c+crypto" >"$K/build.log" 2>&1; then
    grep -nE 'error:|undefined reference|Error [0-9]' "$K/build.log" | head -30 >&2
    echo "the kernel build failed, see $K/build.log" >&2; exit 1
  fi
  "${M[@]}" install INSTALL_PATH="$K/install" >/dev/null 2>&1
  check
  ls -la "$K/install/lib/lkl.o"
}
case ${1:-build} in
  tree) tree ;; build) build ;; check) check ;; want) want ;;
  diff) git -C "$K/src" add -A -N . && git -C "$K/src" diff patches ;;
  *) sed -n 3,8p "$0"; exit 2 ;;
esac
