// SPDX-License-Identifier: GPL-2.0-or-later
// Project maintainer: EreCore (Dean Schroeder)
package com.android.server.wifi;

import android.content.Context;
import android.util.Log;
import com.android.server.SystemService;

/**
 * What SystemServer starts from service-wifi.jar when the phone has android.hardware.wifi. An app only gets a WifiManager
 * when it has (WifiFrameworkInitializer), and Android's own service looks for hardware and takes 5.5 MB of code for it.
 */
public final class WifiService extends SystemService {
	public WifiService(Context context) {
		super(context);
	}

	@Override public void onStart() {
		try {
			publishBinderService(Context.WIFI_SERVICE, new NoWifi());
		} catch (ReflectiveOperationException e) {
			Log.e("NoWifi", "Apps find no Wi-Fi service", e);
		}
	}
}
