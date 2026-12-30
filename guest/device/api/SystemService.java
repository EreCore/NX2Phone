/* SPDX-License-Identifier: GPL-2.0-or-later
 * Compile-only declarations provided at runtime by services.jar.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package com.android.server;
import android.content.Context;
import android.os.IBinder;
public abstract class SystemService {
	public SystemService(Context context) {}
	public abstract void onStart();
	public void onBootPhase(int phase) {}
	protected final void publishBinderService(String name, IBinder service) {}
	public static final int PHASE_ACTIVITY_MANAGER_READY = 550;
	public static final int PHASE_THIRD_PARTY_APPS_CAN_START = 600;
}
