#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The disk for stage 3: SurfaceFlinger and the start animation from the official package, and our
# services and drivers. Project maintainer: EreCore (Dean Schroeder)
#   tools/disk/picture_disk.sh [target folder, default build-package/picture]
# Whether a disk may be passed on is checked by tools/release/publish.py.
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)
P=${NX2P_PACKAGE:-$Q/external/package}
Z=${1:-$Q/build-package/picture}
[ -d "$P/system" ] || { echo "The package is missing: $P" >&2; exit 2; }
mkdir -p "$Q/build-bionic"
"$Q/tools/bionic/services.sh" "$Q/build-bionic" > "$Q/build-bionic/services.log" 2>&1 || { tail -20 "$Q/build-bionic/services.log" >&2; exit 1; }
u=$(mktemp -d); trap 'rm -rf "$u"' EXIT
cp -a "$Q/build-bionic/vendor" "$u/vendor"
# Nobody starts battery, power and sound (guest/hal) here. SurfaceFlinger waits without end for whatever is declared as there.
rm -f "$u"/vendor/bin/hw/vendor.nx2.hal-service "$u"/vendor/etc/init/nx2_hal.rc "$u"/vendor/etc/vintf/manifest/nx2_hal.xml "$u"/vendor/etc/permissions/nx2_features.xml
rm -f "$u"/vendor/bin/nx2{apex,wrap,bpf}   # only for the unchanged init.rc and Java, see core_disk.sh
mkdir -p "$u/vendor/etc/selinux" "$u/system/etc/init/hw"
cp "$Q"/os/init/vendor/etc/{cgroups.json,task_profiles.json,ueventd.rc} "$u/vendor/etc/"
cp "$Q/os/init/nx2phone-picture.rc" "$u/system/etc/init/hw/"   # for the real init (nx2start -i)
python3 "$Q/os/init/policy/build.py" "$u/vendor/etc/selinux" --package "$P" > "$Q/build-bionic/policy.log" 2>&1 || { tail -20 "$Q/build-bionic/policy.log" >&2; exit 1; }
mkdir -p "$Z"
python3 -I "$Q/tools/disk/disk.py" "$P" "$Q/tools/disk/selection/picture.txt" "$Z" --over "$u"
