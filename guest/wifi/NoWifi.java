// SPDX-License-Identifier: GPL-2.0-or-later
// Project maintainer: EreCore (Dean Schroeder)
package com.android.server.wifi;

import android.net.DhcpInfo;
import android.net.wifi.WifiInfo;
import android.os.Binder;
import android.os.Parcel;
import android.os.RemoteException;
import android.util.SparseArray;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * The Wi-Fi of a phone that has none of its own: the console does that, and the phone hangs on a cable.
 *
 * Without it getSystemService("wifi") gives an app nothing at all. Real phones always have it, so many apps do not look:
 * A large video app ended whenever it started. This one says what the real one says while Wi-Fi is switched off, to every question
 * in Android's own list: not connected, nothing found, not possible. The list is read from the class Android's side uses,
 * so its numbers fit whatever version that is.
 */
final class NoWifi extends Binder {
	private static final String INTERFACE = "android.net.wifi.IWifiManager";
	private final SparseArray<Method> questions = new SparseArray<>();
	private final WifiInfo connection = new WifiInfo.Builder().build();     // unknown name, no address, no signal

	NoWifi() throws ReflectiveOperationException {
		attachInterface(null, INTERFACE);
		Class<?> stub = Class.forName(INTERFACE + "$Stub");
		for (Method question : Class.forName(INTERFACE).getDeclaredMethods()) {
			Field number = stub.getDeclaredField("TRANSACTION_" + question.getName());
			number.setAccessible(true);
			questions.put(number.getInt(null), question);
		}
	}

	@Override protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) throws RemoteException {
		Method question = questions.get(code);
		if (question == null) return super.onTransact(code, data, reply, flags);
		data.enforceInterface(INTERFACE);
		if (reply == null || (flags & FLAG_ONEWAY) != 0) return true;
		reply.writeNoException();
		switch (question.getName()) {
		case "getWifiEnabledState":     // WIFI_STATE_DISABLED
		case "acquireWifiLock":         // true: apps only want to be sure that Wi-Fi does not go to sleep
		case "addNetworkSuggestions":   // STATUS_NETWORK_SUGGESTIONS_ERROR_INTERNAL, and 0 would be a success
		case "removeNetworkSuggestions":
			reply.writeInt(1);
			break;
		case "startLocalOnlyHotspot":   // ERROR_GENERIC: with 0 the app would wait for a hotspot
			reply.writeInt(2);
			break;
		case "getWifiApEnabledState":   // WIFI_AP_STATE_DISABLED
			reply.writeInt(11);
			break;
		case "addOrUpdateNetwork":      // the number of the network that was saved
			reply.writeInt(-1);
			break;
		case "getConnectionInfo":       // never null on a real phone
			reply.writeTypedObject(connection, 0);
			break;
		case "getDhcpInfo":
			reply.writeTypedObject(new DhcpInfo(), 0);
			break;
		default:
			Class<?> answer = question.getReturnType();
			if (answer == String.class) {
				reply.writeString(null);
			} else if (answer != void.class) {
				if (answer.getSimpleName().equals("ParceledListSlice")) reply.writeInt(1);      // a list is there ...
				reply.writeInt(0);      // ... and empty. Also 0, false, null, and an empty array or map
			}
		}
		return true;
	}
}
