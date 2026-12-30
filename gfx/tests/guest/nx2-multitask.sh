#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Multitasking in a real KDE Plasma 6 session (sandbox MKW). nx2fb starts
#   /usr/lib/nx2linux/nx2-desktop.sh /usr/local/bin/nx2-multitask.sh MODE
# so the session's environment is set; this script starts Plasma itself and
# then several programs at the same time:
#   apps     Konsole + Dolphin + Kate
#   firefox  Firefox (Wayland); firefox-konsole: Konsole as well
#   firefox-desktop  Firefox as Plasma's launcher starts it on the console
#            (0.6.2, hardware 0.6.1 session 000025: one argument, no
#            --no-remote, no URL), through the menu entry with KIO
#            (NX2_MT_FF_LAUNCH=wrapper: the wrapper without arguments, the
#            exact exec of the hardware log); a second start the same way
#            (remote: a window of the running Firefox), a page through a
#            third call, then Konsole and Dolphin next to it
#   menu     Konsole in Plasma's menu (KService menu test) and Kickoff's
#            favorites, Konsole started through its menu entry, and the
#            time Dolphin needs for its window (0.6.2)
# Every window must show up in KWin's window list while all of them run;
# then they are closed and must end. Result: /tmp/nx2-mt.log, and
# /tmp/nx2-mt-ok = "multitask-MODE" when everything was seen and ended.
set -u
mode=${1:-apps}
# firefox-desktop: launch (kio|wrapper) and an optional stack limit in KiB
# for Firefox alone (nx2-desktop.sh's sessions have 2048)
NX2_MT_FF_LAUNCH=${2:-kio} NX2_MT_FF_STACK=${3:-}
log=/tmp/nx2-mt.log
exec >"$log" 2>&1
t0=$SECONDS
say() { printf '[%3ds] %s\n' "$((SECONDS - t0))" "$*"; }

export QT_FORCE_STDERR_LOGGING=1
startplasma-wayland 2>/tmp/kwin.log &
plasma=$!
# what programs started from Plasma's launcher inherit (startplasma-wayland
# sets it for its own children only)
export WAYLAND_DISPLAY=wayland-0 QT_QPA_PLATFORM='wayland;xcb' QT_QPA_PLATFORMTHEME=KDE \
	GDK_BACKEND=wayland,x11 MOZ_ENABLE_WAYLAND=1 KDE_SESSION_VERSION=6

# D-Bus calls with dbus-send: one thread and no Qt start per call (qdbus6
# is a Qt program with two) - the test itself uses the 128 host threads too
call() {
	dbus-send --session --print-reply=literal --dest="$1" "${@:2}"
}

# the panel is up once plasmashell answers on the session bus
for ((i = 0; i < 120; i++)); do
	call org.kde.plasmashell /PlasmaShell org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1 && break
	sleep 2
done
say "plasmashell on the bus (try $i)"

windows() {
	local label=$1 script=/tmp/nx2-mt-$1.js id
	cat >"$script" <<JS
for (const w of workspace.windowList()) {
    if (w.normalWindow)
        print("NX2MT $label " + w.resourceClass + " | " + w.caption + " | " + w.frameGeometry.width + "x" + w.frameGeometry.height);
}
JS
	id=$(call org.kde.KWin /Scripting org.kde.kwin.Scripting.loadScript string:"$script" string:"nx2-mt-$label") || return 1
	id=${id##* }
	id=${id//[^0-9]/}
	call org.kde.KWin /Scripting/Script"$id" org.kde.kwin.Script.run >/dev/null
	sleep 2
	grep -F "NX2MT $label " /tmp/kwin.log
}

# threads of all processes (the kernel's tasks: one per guest thread), and
# the processes with 4 or more of them
threads() {
	local f k v n name total=0 big=
	for f in /proc/[0-9]*/status; do
		n= name=
		while read -r k v _; do
			case $k in
			Name:) name=$v ;;
			Threads:) n=$v && break ;;
			esac
		done <"$f" 2>/dev/null
		[[ -n $n ]] || continue
		total=$((total + n))
		((n >= 4)) && big+=" $name:$n"
	done
	say "threads (kernel tasks incl. kernel threads): $total;$big"
}

# ---- 0.6.2: windows with KWin's own time stamps ----
# A KWin script prints every new window with Date.now() (milliseconds);
# now_ms is the same clock here, so "launch -> window" needs no polling
# precision.
now_ms() { local t=${EPOCHREALTIME/[.,]/}; REPLY=$((10#$t / 1000)); }
watch_windows() {
	local id
	cat >/tmp/nx2-mt-watch.js <<'JS'
workspace.windowAdded.connect(function (w) {
    print("NX2MT added " + Date.now() + " " + w.resourceClass + " | " + w.caption);
});
JS
	id=$(call org.kde.KWin /Scripting org.kde.kwin.Scripting.loadScript string:/tmp/nx2-mt-watch.js \
		string:nx2-mt-watch) || return 1
	id=${id##* }
	call org.kde.KWin /Scripting/Script"${id//[^0-9]/}" org.kde.kwin.Script.run >/dev/null
}
# wait_added CLASS N SECONDS: until the N-th window of CLASS was added;
# REPLY = KWin's time stamp of it (ms), status 1 after SECONDS
wait_added() {
	local i hits
	for ((i = 0; i < $3; i++)); do
		hits=$(grep -E "NX2MT added [0-9]+ ([a-z]+\.)*$1 " /tmp/kwin.log | sed -n "$2p")
		if [[ $hits =~ NX2MT\ added\ ([0-9]+) ]]; then
			REPLY=${BASH_REMATCH[1]}
			return 0
		fi
		sleep 1
	done
	return 1
}
# pids of processes named $1 (oldest first)
pids_of() {
	local f c out=
	for f in /proc/[0-9]*/comm; do
		read -r c 2>/dev/null <"$f" && [[ $c == "$1" ]] && out+=" ${f//[^0-9]/}"
	done
	REPLY=$(printf '%s\n' $out | sort -n | tr '\n' ' ')
}
gone() {   # gone PID SECONDS
	local i
	for ((i = 0; i < $2; i++)); do
		kill -0 "$1" 2>/dev/null || return 0
		sleep 1
	done
	return 1
}
close_windows() {   # close_windows REGEX: KWin's close button for matching classes
	local id
	cat >/tmp/nx2-mt-close.js <<JS
for (const w of [...workspace.windowList()]) {
    if (w.normalWindow && /($1)/i.test(w.resourceClass)) {
        print("NX2MT close " + w.resourceClass);
        w.closeWindow();
    }
}
JS
	id=$(call org.kde.KWin /Scripting org.kde.kwin.Scripting.loadScript string:/tmp/nx2-mt-close.js \
		string:nx2-mt-close-$RANDOM) || return 1
	id=${id##* }
	call org.kde.KWin /Scripting/Script"${id//[^0-9]/}" org.kde.kwin.Script.run >/dev/null
}
launch_firefox() {   # as the menu does it (or the bare wrapper), output appended
	(
		[[ -n $NX2_MT_FF_STACK ]] && ulimit -s "$NX2_MT_FF_STACK"
		if [[ $NX2_MT_FF_LAUNCH == wrapper ]]; then
			exec /usr/lib/nx2linux/bin/firefox
		fi
		exec kioclient exec /usr/share/applications/firefox.desktop
	) >>/tmp/nx2-mt-firefox.log 2>&1 &
}

t03_firefox() {
	local t main page=0 i
	say "firefox-desktop: launch=$NX2_MT_FF_LAUNCH, stack limit for Firefox ${NX2_MT_FF_STACK:-$(ulimit -s)} KiB"
	grep -m1 '^Exec=' /usr/share/applications/firefox.desktop | sed 's/^/  menu entry: /'
	now_ms; t=$REPLY
	launch_firefox
	if wait_added firefox 1 300; then
		say "firefox window after $((REPLY - t)) ms (first start, 1 argument)"
	else
		say "no firefox window after 300 s"; return 1
	fi
	pids_of firefox; main=${REPLY%% *}
	say "firefox main process: pid $main (all: $REPLY)"
	sleep 10
	# second start from the menu: the new process hands over to the running one
	now_ms; t=$REPLY
	launch_firefox
	if wait_added firefox 2 180; then
		say "second firefox window after $((REPLY - t)) ms (remote, same process: $(kill -0 "$main" 2>/dev/null && echo yes || echo no))"
	else
		say "no second firefox window"; return 1
	fi
	pids_of firefox
	say "firefox processes after the second start: $REPLY"
	# a page through the running Firefox (remote with a URL)
	/usr/lib/nx2linux/bin/firefox 'data:text/html,<title>NX2T03OK</title><body style="background:%23fff;font:40px sans-serif">NX2Linux 0.6.2: Firefox OK</body>' \
		>>/tmp/nx2-mt-firefox.log 2>&1 &
	for ((i = 0; i < 12; i++)); do
		sleep 10
		windows "ff$i" | grep -q 'NX2T03OK' && { page=1; break; }
	done
	((page)) && say "page rendered: window caption NX2T03OK" || { say "page NX2T03OK not shown"; return 1; }
	# multitasking next to it
	now_ms; t=$REPLY
	konsole >/tmp/nx2-mt-konsole.log 2>&1 &
	pids[konsole]=$!
	dolphin /root >/tmp/nx2-mt-dolphin.log 2>&1 &
	pids[dolphin]=$!
	wait_added konsole 1 240 && say "konsole window after $((REPLY - t)) ms (next to Firefox)" || return 1
	wait_added dolphin 1 240 && say "dolphin window after $((REPLY - t)) ms (next to Firefox)" || return 1
	windows all
	threads
	sleep "${NX2_MT_HOLD:-10}"
	kill -0 "$main" 2>/dev/null || { say "firefox ended early"; return 1; }
	close_windows 'firefox|konsole|dolphin'
	say "windows closed through KWin"
	gone "$main" 90 && say "firefox ended" || { say "firefox did not end"; return 1; }
	for app in konsole dolphin; do
		gone "${pids[$app]}" 60 || { say "$app did not end"; return 1; }
		wait "${pids[$app]}"
		say "$app ended, status $?"
	done
	return 0
}

t03_menu() {
	local t f
	# KService's menu as KDE's programs build it in this session
	say "XDG_MENU_PREFIX=${XDG_MENU_PREFIX:-<unset>}"
	kbuildsycoca6 --menutest >/tmp/nx2-mt-menu.txt 2>/tmp/nx2-mt-menu.err
	say "menu test: $(wc -l </tmp/nx2-mt-menu.txt) entries, $(cut -f1 /tmp/nx2-mt-menu.txt | sort -u | wc -l) categories"
	grep -i konsole /tmp/nx2-mt-menu.txt | sed 's/^/  /'
	grep -q $'^System/\torg.kde.konsole.desktop' /tmp/nx2-mt-menu.txt &&
		say "konsole in the menu under System" || { say "konsole missing in the menu"; f=1; }
	grep -iE '(Action Restrictions|shell_access)' /etc/xdg/kdeglobals /root/.config/kdeglobals 2>/dev/null &&
		{ say "kiosk restriction found"; f=1; }
	# Kickoff's favorites (kactivitymanagerd)
	for ((t = 0; t < 120; t++)); do
		[[ -e /root/.config/nx2linux/kickoff-konsole-062 ]] && break
		sleep 1
	done
	call org.kde.ActivityManager /ActivityManager/Resources/Linking \
		org.kde.ActivityManager.ResourcesLinking.IsResourceLinkedToActivity \
		string:org.kde.plasma.favorites.applications string:applications:org.kde.konsole.desktop \
		string::global >/tmp/nx2-mt-fav.txt 2>&1
	say "konsole among Kickoff's favorites: $(tr -s ' \n' ' ' </tmp/nx2-mt-fav.txt)"
	grep -q true /tmp/nx2-mt-fav.txt || f=1
	# Dolphin's window (KIO's KSambaShare asks Samba's net while it starts)
	now_ms; t=$REPLY
	dolphin /root >/tmp/nx2-mt-dolphin.log 2>&1 &
	pids[dolphin]=$!
	wait_added dolphin 1 240 && say "dolphin window after $((REPLY - t)) ms" || { say "no dolphin window"; f=1; }
	# Konsole through its menu entry (KService, as Kickoff starts it)
	now_ms; t=$REPLY
	kioclient exec /usr/share/applications/org.kde.konsole.desktop >/tmp/nx2-mt-konsole.log 2>&1 &
	wait_added konsole 1 240 && say "konsole window (menu entry) after $((REPLY - t)) ms" ||
		{ say "konsole did not start from its menu entry"; f=1; }
	# the launcher is open for nx2fb's pictures in the meantime (NX2FB_SCRIPT)
	sleep "${NX2_MT_HOLD:-40}"
	windows menu
	threads
	close_windows 'konsole|dolphin'
	pids_of konsole
	for p in $REPLY ${pids[dolphin]}; do
		gone "$p" 60 || { say "pid $p did not end"; f=1; }
	done
	say "windows closed"
	return "${f:-0}"
}

declare -A pids
expect=()
case $mode in
firefox-desktop | menu)
	export QT_QPA_PLATFORM='wayland;xcb'
	for ((i = 0; i < 120; i++)); do
		[[ -S /run/user/0/wayland-0 ]] && call org.kde.KWin /KWin org.freedesktop.DBus.Peer.Ping \
			>/dev/null 2>&1 && break
		sleep 1
	done
	watch_windows || say "KWin window watcher not loaded"
	ok=0
	if [[ $mode == menu ]]; then t03_menu && ok=1; else t03_firefox && ok=1; fi
	windows closed
	threads
	((ok)) && printf 'multitask-%s\n' "$mode" >/tmp/nx2-mt-ok
	say "result ok=$ok"
	wait "$plasma"
	exit 0
	;;
apps)
	printf 'NX2Linux 0.6.1 multitasking\n' >/tmp/NX2Linux-MT.txt
	konsole >/tmp/nx2-mt-konsole.log 2>&1 &
	pids[konsole]=$!
	dolphin /root >/tmp/nx2-mt-dolphin.log 2>&1 &
	pids[dolphin]=$!
	kate -n /tmp/NX2Linux-MT.txt >/tmp/nx2-mt-kate.log 2>&1 &
	pids[kate]=$!
	expect=(konsole dolphin kate)
	settle=${NX2_MT_SETTLE:-60}
	;;
firefox | firefox-konsole)
	/usr/lib/nx2linux/bin/firefox --no-remote 'data:text/html,<body style="background:%23fff;font:40px sans-serif">NX2Linux_061_Wayland_Firefox_OK</body>' \
		>/tmp/nx2-mt-firefox.log 2>&1 &
	pids[firefox]=$!
	expect=(firefox)
	if [[ $mode == firefox-konsole ]]; then
		konsole >/tmp/nx2-mt-konsole.log 2>&1 &
		pids[konsole]=$!
		expect+=(konsole)
	fi
	settle=${NX2_MT_SETTLE:-150}
	;;
esac
say "started: ${!pids[*]}"

seen=()
for ((waited = 0; waited < settle; waited += 10)); do
	sleep 10
	list=$(windows "w$waited") || continue
	seen=()
	for app in "${expect[@]}"; do
		grep -qiE "NX2MT w$waited ([a-z]+\.)*$app " <<<"$list" && seen+=("$app")
	done
	say "windows after $((waited + 10)) s: ${seen[*]:-none}"
	[[ ${#seen[@]} == "${#expect[@]}" ]] && break
done
printf '%s\n' "$list"
threads
ok=1
for app in "${expect[@]}"; do
	kill -0 "${pids[$app]}" 2>/dev/null || { say "$app ended early"; ok=0; }
done
[[ ${#seen[@]} == "${#expect[@]}" ]] || { say "missing windows"; ok=0; }
# keep all of them running together for a while
sleep "${NX2_MT_HOLD:-10}"
threads

# close the windows as a user would (KWin's close button); each program
# must then end by itself with status 0
pattern=$(IFS='|'; echo "${expect[*]}")
cat >/tmp/nx2-mt-close.js <<JS
for (const w of [...workspace.windowList()]) {
    if (w.normalWindow && /($pattern)/i.test(w.resourceClass)) {
        print("NX2MT close " + w.resourceClass);
        w.closeWindow();
    }
}
JS
id=$(call org.kde.KWin /Scripting org.kde.kwin.Scripting.loadScript string:/tmp/nx2-mt-close.js string:nx2-mt-close) && {
	id=${id##* }
	call org.kde.KWin /Scripting/Script"${id//[^0-9]/}" org.kde.kwin.Script.run >/dev/null
}
say "windows closed through KWin"
for app in "${expect[@]}"; do
	for ((i = 0; i < 60; i++)); do
		kill -0 "${pids[$app]}" 2>/dev/null || break
		sleep 1
	done
	if kill -0 "${pids[$app]}" 2>/dev/null; then
		say "$app did not end after its window was closed"
		kill -TERM "${pids[$app]}" 2>/dev/null
		sleep 5
		kill -KILL "${pids[$app]}" 2>/dev/null
		ok=0
	fi
	wait "${pids[$app]}"
	status=$?
	say "$app ended, status $status"
	((status == 0)) || ok=0
done
list=$(windows closed)
printf '%s\n' "$list"
threads
((ok)) && printf 'multitask-%s\n' "$mode" >/tmp/nx2-mt-ok
say "result ok=$ok"
wait "$plasma"
