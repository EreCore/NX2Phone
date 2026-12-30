/* SPDX-License-Identifier: GPL-2.0-or-later
 * Zero-overhead Quick Settings tile inside SystemUI (replaces unused SyncTile)
 * cycling NX2Phone's input mode: 0 = Controller, 1 = Touch, 2 = both.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package com.android.systemui.qs.tiles;

import android.content.Intent;
import android.database.ContentObserver;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.util.Log;
import com.android.internal.logging.MetricsLogger;
import com.android.systemui.animation.Expandable;
import com.android.systemui.plugins.ActivityStarter;
import com.android.systemui.plugins.FalsingManager;
import com.android.systemui.plugins.qs.QSTile;
import com.android.systemui.plugins.statusbar.StatusBarStateController;
import com.android.systemui.qs.QSHostAdapter;
import com.android.systemui.qs.QsEventLoggerImpl;
import com.android.systemui.qs.logging.QSLogger;
import com.android.systemui.qs.tileimpl.QSTileImpl;

public final class SyncTile extends QSTileImpl<QSTile.State> {
	private static final String TAG = "NX2InputTile";
	private static final String KEY = "nx2_input_mode";
	private static final int ICON_CONTROLLER = 0x7f0807bd; /* drawable/ic_qs_ambient_display -> Gamepad */
	private static final int ICON_TOUCH = 0x7f0807e3;      /* drawable/ic_qs_sync -> Touch-Hand */
	private static final int ICON_BOTH = 0x7f0807be;       /* drawable/ic_qs_aod -> Gamepad + Touch */

	private QSTileImpl.DrawableIconWithRes mIconController;
	private QSTileImpl.DrawableIconWithRes mIconTouch;
	private QSTileImpl.DrawableIconWithRes mIconBoth;
	private boolean mListening;
	private ContentObserver mObserver;

	public SyncTile(QSHostAdapter host, QsEventLoggerImpl uiEventLogger,
			Looper backgroundLooper, Handler mainHandler,
			FalsingManager falsingManager, MetricsLogger metricsLogger,
			StatusBarStateController statusBarStateController,
			ActivityStarter activityStarter, QSLogger qsLogger) {
		super(host, uiEventLogger, backgroundLooper, mainHandler, falsingManager,
		      metricsLogger, statusBarStateController, activityStarter, qsLogger);
	}

	private int readMode() {
		try {
			int m = Settings.Global.getInt(mContext.getContentResolver(), KEY, 0);
			return (m >= 0 && m <= 2) ? m : 0;
		} catch (Exception e) {
			return 0;
		}
	}

	@Override
	public QSTile.State newTileState() {
		return new QSTile.BooleanState();
	}

	@Override
	public Intent getLongClickIntent() {
		return null;
	}

	@Override
	public int getMetricsCategory() {
		return 0;
	}

	@Override
	public CharSequence getTileLabel() {
		return "Input";
	}

	@Override
	public void handleClick(Expandable expandable) {
		int cur = readMode();
		int next = (cur + 1) % 3;
		try {
			Settings.Global.putInt(mContext.getContentResolver(), KEY, next);
			Log.i(TAG, "Input mode switched: " + cur + " -> " + next);
		} catch (Exception e) {
			Log.e(TAG, "Cannot persist input mode", e);
		}
		refreshState(null);
	}

	@Override
	public void handleSetListening(boolean listening) {
		if (mListening == listening)
			return;
		mListening = listening;
		try {
			if (listening) {
				if (mObserver == null) {
					Handler h = mUiHandler != null ? mUiHandler : new Handler(Looper.getMainLooper());
					mObserver = new ContentObserver(h) {
						@Override
						public void onChange(boolean selfChange) {
							refreshState(null);
						}
					};
				}
				mContext.getContentResolver().registerContentObserver(
					Settings.Global.getUriFor(KEY), false, mObserver);
				refreshState(null);
			} else if (mObserver != null) {
				mContext.getContentResolver().unregisterContentObserver(mObserver);
			}
		} catch (Exception e) {
			Log.e(TAG, "Input mode observer error", e);
		}
	}

	@Override
	public void handleUpdateState(QSTile.State raw, Object arg) {
		QSTile.BooleanState state = (QSTile.BooleanState) raw;
		int mode = readMode();
		if (mIconController == null) {
			mIconController = QSTileImpl.maybeLoadResourceIcon(ICON_CONTROLLER, mContext);
			mIconTouch = QSTileImpl.maybeLoadResourceIcon(ICON_TOUCH, mContext);
			mIconBoth = QSTileImpl.maybeLoadResourceIcon(ICON_BOTH, mContext);
		}
		state.handlesLongClick = false;
		if (mode == 1) {
			state.icon = mIconTouch;
			state.value = true;
			state.state = 2; /* Tile.STATE_ACTIVE */
			state.label = "Touch";
			state.secondaryLabel = "Touch only";
			state.contentDescription = "Input: touch only";
			state.stateDescription = "Touch only";
		} else if (mode == 2) {
			state.icon = mIconBoth;
			state.value = true;
			state.state = 2; /* Tile.STATE_ACTIVE */
			state.label = "Both";
			state.secondaryLabel = "Controller + Touch";
			state.contentDescription = "Input: controller and touch";
			state.stateDescription = "Controller and touch";
		} else {
			state.icon = mIconController;
			state.value = false;
			state.state = 1; /* Tile.STATE_INACTIVE */
			state.label = "Controller";
			state.secondaryLabel = "Controller only";
			state.contentDescription = "Input: controller only";
			state.stateDescription = "Controller only";
		}
	}
}
