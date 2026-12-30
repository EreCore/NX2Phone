/* SPDX-License-Identifier: GPL-2.0-or-later
 * Compile-only declarations provided at runtime by services.jar on SDK 37.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package com.android.server.wm;
public abstract class ActivityTaskManagerInternal {
	public abstract void registerActivityStartInterceptor(int id, ActivityInterceptorCallback callback);
}
