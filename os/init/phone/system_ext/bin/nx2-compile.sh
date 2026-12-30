#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# The compiled code of an app belongs to the Java classes of one version of the system. After an update
# Android does not use it any more, and here, where nothing is compiled while an app runs, it is several
# times as slow then. So once for every version the apps the user has installed are compiled anew, one
# after the other, behind everything else, and none begins while an app is in front: compiled on four cores
# at once, they left the console 79 MiB, and an app took 25 seconds to open (run 0051). What is still good
# is left alone, and if the phone ends in the middle, the rest comes with the next start.
# Project maintainer: EreCore (Dean Schroeder)
d=/data/misc/nx2phone
now=$(getprop ro.nx2.classes)
[ -n "$now" ] || exit 0
[ "$(cat $d/compiled 2>/dev/null)" = "$now" ] && exit 0
sleep 20
apps=$(cmd package list packages -3 < /dev/null | sed 's/^package://')
if [ -n "$apps" ]; then
	cmd notification post -t "NX2Phone" nx2compile "Your apps are being prepared for this version, once." < /dev/null > /dev/null 2>&1
	for p in $apps; do
		# "1 com.android.launcher3": the start page (guest/device/ConsoleService.java)
		while read -r front < /nx2/front && [ "${front%% *}" != 1 ]; do sleep 5; done
		log -t nx2-apps "compiled for this version: $p: $(cmd package compile -m speed -p PRIORITY_BACKGROUND "$p" < /dev/null 2>&1 | tr '\n' ' ')"
	done
	cmd notification post -t "NX2Phone" nx2compile "Your apps are ready." < /dev/null > /dev/null 2>&1
fi
mkdir -p $d && echo "$now" > $d/compiled
