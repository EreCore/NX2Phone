/* SPDX-License-Identifier: GPL-2.0-or-later
 * The window service updates the display but leaves the listener disabled when
 * a fixed rotation is released after the settings observer has already run.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package com.android.server.wm;

import android.view.IWindowManager;

public final class RotationRefresh {
	public static void refresh(IWindowManager manager) {
		WindowManagerService wm = (WindowManagerService) manager;
		synchronized (wm.mGlobalLock) {
			DisplayContent display = wm.getDefaultDisplayContentLocked();
			if (display != null) display.getDisplayRotation().updateOrientationListener();
		}
	}

	// On Switch 2 (especially in portrait next to the Joy-Con rail), Android's
	// 24dp (~28px) edge swipe zone is too narrow and easily missed when swiping
	// up to reveal the Home/Navigation bar in fullscreen games. Widen the bottom
	// and top edge trigger zones and lower the required drag distance.
	public static String tuneGestures(IWindowManager manager) {
		WindowManagerService wm = (WindowManagerService) manager;
		synchronized (wm.mGlobalLock) {
			DisplayContent display = wm.getDefaultDisplayContentLocked();
			if (display == null) return "no-display";
			DisplayPolicy policy = display.getDisplayPolicy();
			if (policy == null || policy.mSystemGestures == null) return "no-gestures";
			SystemGesturesPointerEventListener sg = policy.mSystemGestures;
			if (sg.mSwipeStartThreshold != null) {
				if (sg.mSwipeStartThreshold.bottom < 72) sg.mSwipeStartThreshold.bottom = 72;
				if (sg.mSwipeStartThreshold.top < 56) sg.mSwipeStartThreshold.top = 56;
			}
			if (sg.mSwipeDistanceThreshold > 14) sg.mSwipeDistanceThreshold = 14;
			return "bottom=" + (sg.mSwipeStartThreshold != null ? sg.mSwipeStartThreshold.bottom : -1)
				+ " top=" + (sg.mSwipeStartThreshold != null ? sg.mSwipeStartThreshold.top : -1)
				+ " dist=" + sg.mSwipeDistanceThreshold;
		}
	}
}
