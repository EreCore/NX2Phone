/* SPDX-License-Identifier: GPL-2.0-or-later
 * Compile-only declarations provided at runtime by services.jar.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package com.android.server;
public final class LocalServices {
	private LocalServices() {}
	public static <T> T getService(Class<T> type) { return null; }
}
