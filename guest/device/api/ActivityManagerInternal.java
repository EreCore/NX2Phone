/* SPDX-License-Identifier: GPL-2.0-or-later
 * Compile-only declarations provided at runtime by framework.jar.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package android.app;
public abstract class ActivityManagerInternal {
	public static final int OOM_ADJ_REASON_COMPONENT_DISABLED = 22;
	public abstract void updateOomAdj(int reason);
}
