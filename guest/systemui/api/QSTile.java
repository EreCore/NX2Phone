/* SPDX-License-Identifier: GPL-2.0-or-later */
package com.android.systemui.plugins.qs;

public interface QSTile {
	abstract class Icon {}

	class State {
		public CharSequence label;
		public CharSequence secondaryLabel;
		public CharSequence contentDescription;
		public CharSequence stateDescription;
		public Icon icon;
		public int state;
		public boolean handlesLongClick;
	}

	class AdapterState extends State {
		public boolean value;
	}

	class BooleanState extends AdapterState {
		public BooleanState() {}
	}
}
