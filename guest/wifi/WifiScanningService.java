// SPDX-License-Identifier: GPL-2.0-or-later
// Project maintainer: EreCore (Dean Schroeder)
package com.android.server.wifi.scanner;

import android.content.Context;
import com.android.server.SystemService;

/** Started right after WifiService, and nobody misses it: only the system may ask for it, and it looks whether it is there. */
public final class WifiScanningService extends SystemService {
	public WifiScanningService(Context context) {
		super(context);
	}

	@Override public void onStart() {}
}
