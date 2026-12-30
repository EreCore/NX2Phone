// SPDX-License-Identifier: GPL-2.0-or-later
// Project maintainer: EreCore (Dean Schroeder)
package nx2phone.wait;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.ResolveInfo;
import android.graphics.Color;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.UserManager;
import android.view.Gravity;
import android.widget.TextView;

/**
 * The first start page. Until the user's storage is open only programs that say so in their manifest
 * may run, and the launcher is none of them. Android has the settings app show an empty page
 * meanwhile (FallbackHome), which takes the console twenty seconds. This one does the same and is small.
 */
public final class Wait extends Activity {
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Runnable look = this::look;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final TextView text = new TextView(this);
        text.setText("NX2Phone");
        text.setTextSize(28);
        text.setTextColor(Color.WHITE);
        text.setBackgroundColor(Color.BLACK);
        text.setGravity(Gravity.CENTER);
        setContentView(text);
    }

    @Override
    protected void onResume() {
        super.onResume();
        look();
    }

    @Override
    protected void onPause() {
        handler.removeCallbacks(look);
        super.onPause();
    }

    /** Once another start page answers this one goes, and the system starts the other. */
    private void look() {
        if (getSystemService(UserManager.class).isUserUnlocked()) {
            final Intent home = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME);
            final ResolveInfo next = getPackageManager().resolveActivity(home, 0);
            if (next != null && !getPackageName().equals(next.activityInfo.packageName)) {
                finish();
                return;
            }
        }
        handler.postDelayed(look, 100);
    }
}
