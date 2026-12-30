#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The disk "core": the unchanged start script of the phone (init.rc) with the native services
# that system_server waits for. Project maintainer: EreCore (Dean Schroeder)
#   tools/disk/core_disk.sh [target folder, default build-package/core] [folder on top of it]
# Whether a disk may be passed on is checked by tools/release/publish.py.
# SELECTION=<list>: another selection on top of it (phone_disk.sh)
# PREPARED=<nx2prepare>: code prepared for the loader, apps only with the console's languages (disk.py)
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); P=${NX2P_PACKAGE:-$Q/external/package}; Z=${1:-$Q/build-package/core}
[ -d "$P/system" ] || { echo "The package is missing: $P" >&2; exit 2; }
"$Q/tools/bionic/services.sh" "$Q/build-bionic" > "$Q/build-bionic/services.log" 2>&1 || { tail -20 "$Q/build-bionic/services.log" >&2; exit 1; }
"$Q/tools/bionic/keys.sh" "$Q/build-bionic" > "$Q/build-bionic/keymint.log" 2>&1 || { tail -20 "$Q/build-bionic/keymint.log" >&2; exit 1; }
u=$(mktemp -d); trap 'rm -rf "$u"' EXIT
cp -a "$Q/build-bionic/vendor" "$u/vendor"; mkdir -p "$u/vendor/etc/selinux" "$u/system/bin"
cp "$Q"/os/init/vendor/etc/{cgroups.json,task_profiles.json,ueventd.rc} "$u/vendor/etc/"
mv "$u/vendor/bin/nx2apex" "$u/system/bin/apexd"   # init lets only a program of this name into the new namespace
mv "$u/vendor/bin/nx2wrap" "$u/system/bin/app_process32"   # starts apps, see dexpatch.py
cp -a "$Q/os/init/core/." "$u/"
python3 -I "$Q/tools/disk/adapt.py" "$P" "$u"
[ -z "${2:-}" ] || cp -a "$2/." "$u/"
python3 "$Q/os/init/policy/build.py" "$u/vendor/etc/selinux" --package "$P" > "$Q/build-bionic/policy.log" 2>&1 || { tail -20 "$Q/build-bionic/policy.log" >&2; exit 1; }
mkdir -p "$Z"
python3 -I "$Q/tools/disk/disk.py" "$P" "${SELECTION:-$Q/tools/disk/selection/core.txt}" "$Z" --over "$u" ${PREPARED:+--languages --prepare "$PREPARED" --store "$Q/build-package/store"}
