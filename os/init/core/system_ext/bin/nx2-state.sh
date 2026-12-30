#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Once a minute: how much of the kernel's memory is left and which programs run.
# It goes to the kernel's log and so to the SD card.
# Project maintainer: EreCore (Dean Schroeder)
while sleep "${1:-60}"; do
	grep -E '^(MemFree|Active.file|Inactive.file|Unevictable|Slab|KernelStack):' /proc/meminfo | tr -s ' \n' ' '; echo
	ps -A -o PID,PPID,NAME | tail -n +2 | tr -s ' ' | tr '\n' ',' | cut -c1-900; echo
done 2>&1 | while read -r z; do echo "nx2-state: $z"; done > /dev/kmsg
