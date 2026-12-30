/* SPDX-License-Identifier: GPL-2.0-or-later
 * Compile-only subset of the SDK 37 window service.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package android.view;
import android.os.RemoteException;
public interface IWindowManager {
	int FIXED_TO_USER_ROTATION_DISABLED = 1;
	int FIXED_TO_USER_ROTATION_ENABLED = 2;
	void setIgnoreOrientationRequest(int displayId, boolean ignore) throws RemoteException;
	void setFixedToUserRotation(int displayId, int mode) throws RemoteException;
	int getDefaultDisplayRotation() throws RemoteException;
}
