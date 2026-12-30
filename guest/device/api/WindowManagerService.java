/* SPDX-License-Identifier: GPL-2.0-or-later
 * Compile-only declarations provided by services.jar on SDK 37.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package com.android.server.wm;
import android.graphics.Rect;
import android.view.IWindowManager;

abstract class WindowManagerService implements IWindowManager {
	WindowManagerGlobalLock mGlobalLock;
	abstract DisplayContent getDefaultDisplayContentLocked();
}
class WindowManagerGlobalLock {}
abstract class DisplayContent {
	public abstract DisplayRotation getDisplayRotation();
	public abstract DisplayPolicy getDisplayPolicy();
}
abstract class DisplayRotation {
	public abstract void updateOrientationListener();
}
class DisplayPolicy {
	public SystemGesturesPointerEventListener mSystemGestures;
}
class SystemGesturesPointerEventListener {
	public final Rect mSwipeStartThreshold = new Rect();
	public int mSwipeDistanceThreshold;
}
