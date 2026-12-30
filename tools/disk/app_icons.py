#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# Icons for the apps of the package: a white glyph on a colour gradient. Project maintainer: EreCore (Dean Schroeder)
#   app_icons.py <aapt2> <framework-res.apk> <target folder> [sign.sh]
# And the tiles of the quick settings: what there is here, the important ones first. And the network: the phone's
# card (eth0) ends in the console, with fixed addresses (kernel/net/net.c). "*" are the usual capabilities.
# For each app an overlay is made (Runtime Resource Overlay) that only replaces its icon. The apps
# themselves stay as they are. The shape comes from the system (config_icon_mask, phone_disk.sh).
import json
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parents[2]
GLYPHS = json.loads((HERE / "guest/icons/glyphs.json").read_text())
APPS = {   # package: name, glyph, colours top left and bottom right, type and name of the icon
	"com.android.settings": ("settings", "settings", "#9AA7C2", "#55627F", "drawable", "ic_launcher_settings"),
	"com.android.calculator2": ("calculator", "calculate", "#4FD18B", "#149A5B", "mipmap", "ic_launcher"),
	"com.android.documentsui": ("files", "folder", "#FFCF4A", "#F79A1E", "mipmap", "ic_launcher"),
	"org.lineageos.glimpse": ("gallery", "photo_library", "#FF7BB0", "#D92C7C", "mipmap", "ic_launcher"),
	"com.android.deskclock": ("clock", "schedule", "#7C8CFF", "#3B42CF", "mipmap", "ic_launcher"),
	"org.lineageos.twelve": ("music", "music_note", "#5AA2FF", "#6A45F0", "mipmap", "ic_launcher"),
	"org.lineageos.etar": ("calendar", "calendar_month", "#45D3BD", "#0C9384", "mipmap", "ic_launcher"),
}
NS = 'xmlns:android="http://schemas.android.com/apk/res/android"'
# From the factory they are Wi-Fi, mobile data, cast, pay, flight mode and torch, and there is nothing of that here.
# "sync" is our input tile right in SystemUI (controller / touch / both), without a process of its own.
NETWORK = "eth0;*;ip=10.0.2.15/24 gateway=10.0.2.2 dns=10.0.2.3"
TILES = "rotation,sync,dark,dnd,caffeine,alarm"
SELECTION = "rotation,sync,dark,dnd,modes_dnd,caffeine,alarm,font_scaling,heads_up,inversion,color_correction,reduce_brightness,night"

# Three sharp 24dp icons for our input tile (0=controller, 1=touch, 2=both)
CONTROLLER_ICON = (
	f'<vector {NS} android:width="24dp" android:height="24dp" android:viewportWidth="24" android:viewportHeight="24">'
	'<path android:fillColor="#FFFFFFFF" android:pathData="M21.58,16.09l-1.09,-7.66C20.21,6.46 18.52,5 16.53,5H7.47C5.48,5 3.79,6.46 3.51,8.43l-1.09,7.66C2.2,17.63 3.39,19 4.94,19h0c0.68,0 1.32,-0.27 1.8,-0.75L9,16h6l2.25,2.25c0.48,0.48 1.13,0.75 1.8,0.75h0C20.61,19 21.8,17.63 21.58,16.09z'
	'M11,11H9v2H8v-2H6v-1h2V8h1v2h2V11z'
	'M15,10c-0.55,0 -1,-0.45 -1,-1c0,-0.55 0.45,-1 1,-1s1,0.45 1,1C16,9.55 15.55,10 15,10z'
	'M17,13c-0.55,0 -1,-0.45 -1,-1c0,-0.55 0.45,-1 1,-1s1,0.45 1,1C18,12.55 17.55,13 17,13z"/>'
	'</vector>'
)
TOUCH_ICON = (
	f'<vector {NS} android:width="24dp" android:height="24dp" android:viewportWidth="24" android:viewportHeight="24">'
	'<path android:fillColor="#FFFFFFFF" android:pathData="M9,11.24V7.5C9,6.12 10.12,5 11.5,5S14,6.12 14,7.5v3.74c1.21,-0.81 2,-2.18 2,-3.74C16,5.01 13.99,3 11.5,3S7,5.01 7,7.5C7,9.06 7.79,10.43 9,11.24z'
	'M18.84,15.87l-4.54,-2.26c-0.17,-0.07 -0.35,-0.11 -0.54,-0.11H13v-6C13,6.67 12.33,6 11.5,6S10,6.67 10,7.5v10.74l-3.43,-0.72c-0.08,-0.01 -0.15,-0.03 -0.24,-0.03c-0.31,0 -0.59,0.13 -0.79,0.33l-0.79,0.8l4.94,4.94C10.04,23.84 10.51,24 11,24h6.79c0.98,0 1.81,-0.7 1.97,-1.67l0.8,-4.71C20.73,16.82 19.65,16.21 18.84,15.87z"/>'
	'</vector>'
)
BOTH_ICON = (
	f'<vector {NS} android:width="24dp" android:height="24dp" android:viewportWidth="24" android:viewportHeight="24">'
	'<group android:translateX="-0.5" android:translateY="-1.5" android:scaleX="0.62" android:scaleY="0.62">'
	'<path android:fillColor="#FFFFFFFF" android:pathData="M21.58,16.09l-1.09,-7.66C20.21,6.46 18.52,5 16.53,5H7.47C5.48,5 3.79,6.46 3.51,8.43l-1.09,7.66C2.2,17.63 3.39,19 4.94,19h0c0.68,0 1.32,-0.27 1.8,-0.75L9,16h6l2.25,2.25c0.48,0.48 1.13,0.75 1.8,0.75h0C20.61,19 21.8,17.63 21.58,16.09z'
	'M11,11H9v2H8v-2H6v-1h2V8h1v2h2V11z'
	'M15,10c-0.55,0 -1,-0.45 -1,-1c0,-0.55 0.45,-1 1,-1s1,0.45 1,1C16,9.55 15.55,10 15,10z'
	'M17,13c-0.55,0 -1,-0.45 -1,-1c0,-0.55 0.45,-1 1,-1s1,0.45 1,1C18,12.55 17.55,13 17,13z"/>'
	'</group>'
	'<group android:translateX="9.5" android:translateY="8.5" android:scaleX="0.60" android:scaleY="0.60">'
	'<path android:fillColor="#FFFFFFFF" android:pathData="M9,11.24V7.5C9,6.12 10.12,5 11.5,5S14,6.12 14,7.5v3.74c1.21,-0.81 2,-2.18 2,-3.74C16,5.01 13.99,3 11.5,3S7,5.01 7,7.5C7,9.06 7.79,10.43 9,11.24z'
	'M18.84,15.87l-4.54,-2.26c-0.17,-0.07 -0.35,-0.11 -0.54,-0.11H13v-6C13,6.67 12.33,6 11.5,6S10,6.67 10,7.5v10.74l-3.43,-0.72c-0.08,-0.01 -0.15,-0.03 -0.24,-0.03c-0.31,0 -0.59,0.13 -0.79,0.33l-0.79,0.8l4.94,4.94C10.04,23.84 10.51,24 11,24h6.79c0.98,0 1.81,-0.7 1.97,-1.67l0.8,-4.71C20.73,16.82 19.65,16.21 18.84,15.87z"/>'
	'</group>'
	'</vector>'
)


# Target 28: otherwise an overlay may only replace what the app allows, and "Files" does not allow its icon.
def picture(glyph, colour):
	# Glyph: box 0 -960 960 960. Of the area of 108 only the middle 72 are sure to be seen.
	paths = "".join(f'<path android:fillColor="{colour}" android:pathData="{p}"/>' for p in GLYPHS[glyph])
	return (f'<vector {NS} android:width="108dp" android:height="108dp" android:viewportWidth="108" android:viewportHeight="108">'
		f'<group android:scaleX="0.047" android:scaleY="0.047" android:translateX="31.44" android:translateY="76.56">{paths}</group></vector>')


def overlay(aapt2, frame, dest, name, package, files, publish=""):
	"""an overlay for the package with these files in res/"""
	with tempfile.TemporaryDirectory() as t:
		t = pathlib.Path(t)
		for sub, contents in files.items():
			p = t / "res" / sub
			p.parent.mkdir(parents=True, exist_ok=True)
			p.write_text('<?xml version="1.0" encoding="utf-8"?>\n' + contents)
		(t / "AndroidManifest.xml").write_text(f'<manifest {NS} package="nx2phone.{name}" android:versionCode="1" android:versionName="1">'
			f'<uses-sdk android:minSdkVersion="26" android:targetSdkVersion="28"/><overlay android:targetPackage="{package}" {publish}android:isStatic="true" android:priority="900"/>'
			'<application android:hasCode="false" android:label="NX2Phone"/></manifest>')
		subprocess.run([aapt2, "compile", "--dir", str(t / "res"), "-o", str(t / "res.zip")], check=True)
		subprocess.run([aapt2, "link", "-I", frame, "--manifest", str(t / "AndroidManifest.xml"), "-o", str(t / "raw.apk"), str(t / "res.zip")], check=True)
		o = dest / ("NX2Phone" + "".join(w.capitalize() for w in name.split(".")))
		o.mkdir(parents=True, exist_ok=True)
		subprocess.run([str(HERE / "tools/disk/wait_app.sh"), "--sign", str(t / "raw.apk"), str(o / f"{o.name}.apk")], check=True)


def main():
	aapt2, frame, dest = sys.argv[1:4]
	dest = pathlib.Path(dest)
	for package, (name, glyph, top, bottom, which, symbol) in APPS.items():
		overlay(aapt2, frame, dest, f"symbol.{name}", package, {
			f"{which}-anydpi-v26/{symbol}.xml": f'<adaptive-icon {NS}><background android:drawable="@drawable/nx2_background"/>'
				'<foreground android:drawable="@drawable/nx2_glyph"/><monochrome android:drawable="@drawable/nx2_glyph"/></adaptive-icon>',
			"drawable/nx2_background.xml": f'<shape {NS}><gradient android:angle="315" android:startColor="{top}" android:endColor="{bottom}"/></shape>',
			"drawable/nx2_glyph.xml": picture(glyph, "#FFFFFF"),
		})
	overlay(aapt2, frame, dest, "tiles", "com.android.systemui", {
		"values/strings.xml": "<resources>"
			f'<string name="quick_settings_tiles_default_split" translatable="false">{TILES}</string>'
			f'<string name="quick_settings_tiles_stock" translatable="false">{SELECTION}</string>'
			'<string name="quick_settings_sync_label" translatable="false">Input</string></resources>',
		"drawable/ic_qs_ambient_display.xml": CONTROLLER_ICON,
		"drawable/ic_qs_sync.xml": TOUCH_ICON,
		"drawable/ic_qs_aod.xml": BOTH_ICON,
	})
	overlay(aapt2, frame, dest, "network", "com.android.connectivity.resources", {
		"values/arrays.xml": f'<resources><string-array name="config_ethernet_interfaces" translatable="false"><item>{NETWORK}</item></string-array></resources>',
	}, 'android:targetName="ServiceConnectivityResourcesConfig" ')
	print(f"Icons: {len(APPS)} apps, and the tiles and the network")


main()
