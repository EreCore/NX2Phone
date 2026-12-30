#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# The launcher's own bar for tablets falls over with the three buttons (TaskbarNavButtonController), the system's bar
# has them too. The provider of this setting comes up a second after "settings" answers, long before the launcher.
# Project maintainer: EreCore (Dean Schroeder)
n=0
until [ "$(cmd -w settings get --lineage system enable_taskbar 2> /dev/null)" = 0 ]; do
	n=$((n + 1))
	[ $n -le 120 ] || { echo "nx2-values: enable_taskbar could not be set" > /dev/kmsg; exit 1; }
	cmd settings put --lineage system enable_taskbar 0 2> /dev/null
	sleep 1
done
# LineageOS warns at every start that SELinux does not enforce anything. That is so and stays so: here one
# address space holds all programs. Whoever installs NX2Phone reads it in the instructions.
[ "$(cmd settings get --lineage secure trust_warnings 2> /dev/null)" = 0 ] || cmd settings put --lineage secure trust_warnings 0
