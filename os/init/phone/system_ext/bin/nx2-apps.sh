#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Installs what the user has put into the folder "apps" on the card:
# single APKs, split APK folders, and direct .xapk/.apks/.apkm bundles (streamed
# from the host over FIFOs with zero temporary /data copies, plus OBB support).
# Project maintainer: EreCore (Dean Schroeder)
d=/data/nx2apps
[ -s $d/list ] || exit 0
t='	'
while IFS="$t" read -r nr parts size name <&3; do
	how="-r --bypass-low-target-sdk-block --install-reason 4"
	# Medium/large apps (>= 32 MiB) are typically native games or large multi-dex bundles:
	# avoid heavy install-time dex2oat AOT memory spikes and long install stalls.
	[ "$size" -lt 33554432 ] || how="$how --dexopt-compiler-filter verify"
	cmd notification post -t "NX2Phone" "nx2app$nr" "Installing $name" < /dev/null > /dev/null 2>&1
	if [ "$parts" = 0 ]; then
		r=$(cmd package install $how -S "$size" < $d/$nr.0 2>&1)
	else
		r=$(cmd package install-create $how -S "$size" < /dev/null 2>&1)
		id=${r##*\[}; id=${id%%\]*}
		committed=0
		case $id in '' | *[!0-9]*) ;; *)
			while IFS="$t" read -r k len part <&4; do
				case $part in
				OBB:*)
					if [ "$committed" = 0 ]; then
						case $r in
						Success*) r=$(cmd package install-commit "$id" < /dev/null 2>&1) ;;
						*) cmd package install-abandon "$id" < /dev/null > /dev/null 2>&1 ;;
						esac
						committed=1
					fi
					rel=${part#OBB:}
					case $r in
					Success*)
						case $rel in ''|/*|*..*) cat < $d/$nr.$k > /dev/null ;;
						*)
							dst="/sdcard/Android/obb/$rel"
							mkdir -p "$(dirname "$dst")" 2>/dev/null || true
							cat < $d/$nr.$k > "$dst" 2>/dev/null || cat < $d/$nr.$k > /dev/null ;;
						esac ;;
					*) cat < $d/$nr.$k > /dev/null ;;
					esac
					;;
				*)
					case $r in
					Success*) r=$(cmd package install-write -S "$len" "$id" "$part" < $d/$nr.$k 2>&1) ;;
					*) cat < $d/$nr.$k > /dev/null ;;
					esac
					;;
				esac
			done 4< $d/$nr.parts
			if [ "$committed" = 0 ]; then
				case $r in
				Success*) r=$(cmd package install-commit "$id" < /dev/null 2>&1) ;;
				*) cmd package install-abandon "$id" < /dev/null > /dev/null 2>&1 ;;
				esac
			fi ;;
		esac
	fi
	r=$(echo "$r" | tr '\n\t' '  ')
	case $r in Success*) s="$name is installed. X shows all apps." ;; *) s="$name could not be installed: $r" ;; esac
	cmd notification post -t "NX2Phone" "nx2app$nr" "$s" < /dev/null > /dev/null 2>&1
	log -t nx2-apps "$name: $r"
	echo "$nr$t$r" >> $d/result
done 3< $d/list
