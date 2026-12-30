// SPDX-License-Identifier: GPL-2.0-or-later
// Project maintainer: EreCore (Dean Schroeder)
package nx2phone.services;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.net.wifi.WifiInfo;
import android.net.wifi.WifiManager;
import android.os.Bundle;
import android.renderscript.Allocation;
import android.renderscript.Element;
import android.renderscript.RenderScript;
import android.renderscript.ScriptIntrinsicBlur;
import android.renderscript.ScriptIntrinsicColorMatrix;
import android.util.Log;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.Collection;
import java.util.Collections;
import java.util.Set;

/** Asks for what every real phone has and apps therefore never check (build.sh). Everything here has ended an app once. */
public final class Services extends Activity {
	private static final String TAG = "NX2SERVICES";
	/* Of the services in the SDK no app may count on these: they belong to hardware that a phone or tablet can lack */
	private static final Set<String> MAY_BE_MISSING = Set.of("carrier_config", "consumer_ir", "device_lock", "euicc", "fingerprint",
		"media_quality", "midi", "persistent_data_block", "satellite", "servicediscovery", "telephony_ims", "tv_ad", "tv_input",
		"tv_interactive_app", "usb", "wifiaware", "wifip2p", "wifirtt");
	private int bad, asked;

	@Override public void onCreate(Bundle state) {
		super.onCreate(state);
		new Thread(() -> {
			services();
			wifi();
			pictures();     // last: without its library this ended the program, and on the console the game with it
			Log.i(TAG, asked + " questions, " + bad + " failed");
			finish();
		}).start();
	}

	private void check(String what, boolean ok, Object got) {
		asked++;
		if (ok) return;
		bad++;
		Log.e(TAG, "FAILED " + what + ": " + got);
	}

	private void services() {
		StringBuilder without = new StringBuilder();
		for (String name : Names.ALL) {
			Object manager = null, why = "none";
			try {
				manager = getSystemService(name);
			} catch (RuntimeException e) {
				why = e;
			}
			if (manager == null) without.append(' ').append(name);
			check("service " + name, manager != null || MAY_BE_MISSING.contains(name), why);
		}
		Log.i(TAG, "without:" + without);
	}

	private void wifi() {
		WifiManager wifi = getSystemService(WifiManager.class);
		if (wifi == null) return;
		check("switched off", !wifi.isWifiEnabled() && wifi.getWifiState() == WifiManager.WIFI_STATE_DISABLED, wifi.getWifiState());
		check("switching on", !wifi.setWifiEnabled(true) && !wifi.isWifiEnabled(), "it says it did");
		WifiInfo info = wifi.getConnectionInfo();
		check("the connection", info != null && info.getNetworkId() == -1 && info.getIpAddress() == 0 && info.getSSID() != null, info);
		check("the addresses", wifi.getDhcpInfo() != null && wifi.getDhcpInfo().ipAddress == 0, wifi.getDhcpInfo());
		check("a scan", !wifi.startScan() && wifi.getScanResults().isEmpty(), wifi.getScanResults());
		check("suggestions", wifi.addNetworkSuggestions(Collections.emptyList()) != 0 && wifi.getNetworkSuggestions().isEmpty(), "taken");
		WifiManager.WifiLock lock = wifi.createWifiLock(WifiManager.WIFI_MODE_FULL_HIGH_PERF, "probe");
		lock.acquire();
		check("a lock", lock.isHeld(), lock);
		lock.release();
		WifiManager.MulticastLock many = wifi.createMulticastLock("probe");
		many.acquire();
		check("a multicast lock", many.isHeld(), many);
		many.release();
		check("bars", wifi.calculateSignalLevel(-60) >= 0 && wifi.getMaxSignalLevel() >= 0, wifi.getMaxSignalLevel());
		for (Method m : WifiManager.class.getMethods()) {       // the rest: whatever takes nothing and only answers
			String name = m.getName();
			if (m.getParameterCount() != 0 || m.getDeclaringClass() != WifiManager.class || !(name.startsWith("is") || name.startsWith("get"))) continue;
			try {
				Object got = m.invoke(wifi);
				check(name, !(got instanceof Collection) || ((Collection<?>) got).isEmpty(), got);
			} catch (InvocationTargetException e) {
				check(name, e.getCause() instanceof UnsupportedOperationException || e.getCause() instanceof SecurityException, e.getCause());
			} catch (IllegalAccessException e) {
				check(name, false, e);
			}
		}
	}

	/** RenderScript is old, and some apps still blur with it: half black, half white, and in the middle grey afterwards. */
	private void pictures() {
		Bitmap from = Bitmap.createBitmap(64, 64, Bitmap.Config.ARGB_8888), to = from.copy(Bitmap.Config.ARGB_8888, true);
		for (int y = 0; y < 64; y++)
			for (int x = 0; x < 64; x++) from.setPixel(x, y, x < 32 ? Color.BLACK : Color.rgb(255, 0, 0));
		RenderScript rs = RenderScript.create(this);
		Allocation in = Allocation.createFromBitmap(rs, from), out = Allocation.createFromBitmap(rs, to);
		ScriptIntrinsicBlur blur = ScriptIntrinsicBlur.create(rs, Element.U8_4(rs));
		blur.setRadius(8);
		blur.setInput(in);
		blur.forEach(out);
		out.copyTo(to);
		int red = Color.red(to.getPixel(32, 32));
		check("a blur", red > 80 && red < 180 && Color.red(to.getPixel(2, 32)) == 0, red);
		ScriptIntrinsicColorMatrix grey = ScriptIntrinsicColorMatrix.create(rs);
		grey.setGreyscale();
		grey.forEach(in, out);
		out.copyTo(to);
		int c = to.getPixel(50, 10);
		check("a colour matrix", Color.red(c) == Color.green(c) && Color.red(c) > 40 && Color.red(c) < 120, Integer.toHexString(c));
		rs.destroy();
	}
}
