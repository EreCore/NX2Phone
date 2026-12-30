/* SPDX-License-Identifier: GPL-2.0-or-later */
package com.android.systemui.qs.tileimpl;

import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.os.Looper;
import com.android.internal.logging.MetricsLogger;
import com.android.systemui.animation.Expandable;
import com.android.systemui.plugins.ActivityStarter;
import com.android.systemui.plugins.FalsingManager;
import com.android.systemui.plugins.qs.QSTile;
import com.android.systemui.plugins.statusbar.StatusBarStateController;
import com.android.systemui.qs.QSHostAdapter;
import com.android.systemui.qs.QsEventLoggerImpl;
import com.android.systemui.qs.logging.QSLogger;

public abstract class QSTileImpl<TState extends QSTile.State> implements QSTile {
	public final Context mContext = null;
	public final Handler mUiHandler = null;
	public TState mState;

	public static class DrawableIconWithRes extends QSTile.Icon {}

	public QSTileImpl(QSHostAdapter host, QsEventLoggerImpl uiEventLogger,
			  Looper backgroundLooper, Handler mainHandler,
			  FalsingManager falsingManager, MetricsLogger metricsLogger,
			  StatusBarStateController statusBarStateController,
			  ActivityStarter activityStarter, QSLogger qsLogger) {}

	public static DrawableIconWithRes maybeLoadResourceIcon(int resId, Context context) {
		return null;
	}

	public final void refreshState(Object arg) {}
	public abstract TState newTileState();
	public abstract void handleClick(Expandable expandable);
	public abstract void handleUpdateState(TState state, Object arg);
	public abstract Intent getLongClickIntent();
	public abstract CharSequence getTileLabel();
	public void handleSetListening(boolean listening) {}
	public int getMetricsCategory() { return 0; }
}
