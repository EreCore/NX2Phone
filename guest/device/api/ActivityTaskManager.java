/* SPDX-License-Identifier: GPL-2.0-or-later
 * Compile-only declarations provided by framework.jar on SDK 37.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package android.app;
public final class ActivityTaskManager {
	public static native ActivityTaskManager getInstance();
	public native void registerTaskStackListener(TaskStackListener listener);
}
