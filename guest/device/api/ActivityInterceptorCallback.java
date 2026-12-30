/* SPDX-License-Identifier: GPL-2.0-or-later
 * Compile-only declarations provided at runtime by services.jar on SDK 37.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package com.android.server.wm;
import android.content.Intent;
public interface ActivityInterceptorCallback {
	ActivityInterceptResult onInterceptActivityLaunch(ActivityInterceptorInfo info);
	final class ActivityInterceptorInfo {
		public Intent getIntent() { return null; }
	}
	final class ActivityInterceptResult {}
}
