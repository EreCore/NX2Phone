/* SPDX-License-Identifier: GPL-2.0-or-later
 * Compile-only declarations provided by framework.jar on SDK 37.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package android.app;
public abstract class TaskStackListener {
	public abstract void onTaskStackChanged();
	public abstract void onTaskMovedToFront(ActivityManager.RunningTaskInfo info);
	public abstract void onTaskFocusChanged(int id, boolean focused);
}
