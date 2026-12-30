/* SPDX-License-Identifier: GPL-2.0-or-later
 * Couple the display policy to the actual quick settings toggle, including fixed-orientation apps.
 * Project maintainer: EreCore (Dean Schroeder)
 */
package nx2phone.device;
import android.app.ActivityManager;
import android.app.ActivityManagerInternal;
import android.app.ActivityTaskManager;
import android.app.AlarmManager;
import android.app.TaskStackListener;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ApplicationInfo;
import android.content.pm.ActivityInfo;
import android.content.pm.ComponentInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.hardware.display.DisplayManager;
import android.widget.Toast;
import com.android.internal.app.LocalePicker;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.RandomAccessFile;
import java.util.List;
import java.util.Locale;
import android.icu.util.ULocale;
import android.content.ContentResolver;
import android.database.ContentObserver;
import android.os.FileObserver;
import android.os.Handler;
import android.os.LocaleList;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.os.SystemProperties;
import android.provider.Settings;
import android.util.Log;
import android.view.IWindowManager;
import android.view.WindowManagerGlobal;
import com.android.server.LocalServices;
import com.android.server.SystemService;
import com.android.server.statusbar.StatusBarManagerInternal;
import com.android.server.wm.ActivityInterceptorCallback;
import com.android.server.wm.ActivityTaskManagerInternal;
import com.android.server.wm.RotationRefresh;

public final class ConsoleService extends SystemService {
	private static final String TAG = "NX2Device";
	private final Context context;
	private final ContentResolver resolver;
	private final Handler handler = new Handler(Looper.getMainLooper());
	private ComponentName foreground;
	private String game;
	private Toast hint;
	private boolean docked, offline;
	private FileObserver dock, net, start;
	private final String toggle = Settings.System.ACCELEROMETER_ROTATION;
	private static final String INPUT_MODE = "nx2_input_mode";
	private int sentInput = -1;

	public ConsoleService(Context context) {
		super(context);
		this.context = context;
		resolver = context.getContentResolver();
	}

	@Override public void onStart() {
		Log.i(TAG, "Display policy loaded");
	}

	@Override public void onBootPhase(int phase) {
		if (phase == PHASE_THIRD_PARTY_APPS_CAN_START) {
			try {
				ActivityTaskManager.getInstance().registerTaskStackListener(tasks);
				context.getSystemService(DisplayManager.class).registerDisplayListener(display, handler);
				publishControls();
				publishInputMode();
				scheduleCheck();
				dropAdvertising();
				LocalServices.getService(ActivityTaskManagerInternal.class).registerActivityStartInterceptor(PRODUCT, starts);
				watchApps();
			} catch (Exception | LinkageError e) {
				Log.e(TAG, "Cannot register foreground listener", e);
			}
			return;
		}
		if (phase != PHASE_ACTIVITY_MANAGER_READY) return;
		try {
			// Earlier versions used 'user-rotation lock' even on ordinary sensor changes.
			// Release that legacy lock once, never overwrite a later user preference.
			final String migrated = "nx2_rotation_policy";
			if (Settings.Global.getInt(resolver, migrated, 0) == 0 &&
			    Settings.System.putInt(resolver, toggle, 1)) {
				Settings.Global.putInt(resolver, migrated, 1);
			}
			// Prepend our input-mode quick settings tile ("sync") once for existing user /data.
			final String tileMigrated = "nx2_input_tile_v1";
			if (Settings.Global.getInt(resolver, tileMigrated, 0) == 0) {
				String curTiles = Settings.Secure.getString(resolver, "sysui_qs_tiles");
				if (curTiles != null && !curTiles.isEmpty() && !curTiles.contains("sync")) {
					Settings.Secure.putString(resolver, "sysui_qs_tiles", "sync," + curTiles);
				}
				Settings.Global.putInt(resolver, tileMigrated, 1);
			}
			// An app that is made for one size keeps it when the display turns or the console goes into its dock:
			// it was shown small in a corner, with a button to start it again (size compatibility mode). Apps that
			// may be resized get the new size instead, as on every phone.
			if (Settings.Global.getInt(resolver, "force_resizable_activities", 0) != 1) {
				Settings.Global.putInt(resolver, "force_resizable_activities", 1);
			}
			// Until 0.1.0 the phone had the name of the tablet that its system comes from
			if ("Pixel Tablet".equals(Settings.Global.getString(resolver, Settings.Global.DEVICE_NAME)))
				Settings.Global.putString(resolver, Settings.Global.DEVICE_NAME, "NX2Phone");
			// Suppress Android's first-run "Viewing full screen / Got it" banner over games.
			if (!"confirmed".equals(Settings.Secure.getString(resolver, "immersive_mode_confirmations"))) {
				Settings.Secure.putString(resolver, "immersive_mode_confirmations", "confirmed");
			}
			// Halve window/transition/animator durations once for snappier UI and app launches.
			final String animMigrated = "nx2_fast_anim_v1";
			if (Settings.Global.getInt(resolver, animMigrated, 0) == 0) {
				Settings.Global.putFloat(resolver, Settings.Global.WINDOW_ANIMATION_SCALE, 0.5f);
				Settings.Global.putFloat(resolver, Settings.Global.TRANSITION_ANIMATION_SCALE, 0.5f);
				Settings.Global.putFloat(resolver, Settings.Global.ANIMATOR_DURATION_SCALE, 0.5f);
				Settings.Global.putInt(resolver, animMigrated, 1);
			}
			resolver.registerContentObserver(Settings.System.getUriFor(toggle), false,
				new ContentObserver(handler) {
					@Override public void onChange(boolean self) { applyPolicy(); }
				});
			resolver.registerContentObserver(Settings.Global.getUriFor(INPUT_MODE), false,
				new ContentObserver(handler) {
					@Override public void onChange(boolean self) { publishInputMode(); }
				});
			holdStart();
			takeRegion();
			applyPolicy();
			publishInputMode();
			watchDock();
		} catch (Exception | LinkageError e) {
			Log.e(TAG, "Cannot register display policy", e);
		}
	}

	// All consoles start with a copy of the same data, and with it came the number that Android had made up for the phone.
	// When a console says for the first time where it is, this phone gets its own.
	private void ownNumber() {
		Settings.Secure.putString(resolver, Settings.Secure.ANDROID_ID,
			String.format("%016x", new java.security.SecureRandom().nextLong()));
	}

	// The console's language and time zone, "de Europe/Berlin" (stage/control.c). A phone that was never asked takes
	// them over, and later whatever changes on the console. What the user chooses here stays until then.
	private void takeRegion() {
		final String known = "nx2_region";
		try (BufferedReader r = new BufferedReader(new FileReader("/nx2/region"))) {
			final String line = r.readLine();
			final String before = Settings.Global.getString(resolver, known);
			final String[] now = line == null ? new String[0] : line.split(" ");
			if (now.length != 2 || line.equals(before)) return;
			if (before == null) ownNumber();
			final String[] old = before == null ? new String[] { "", "" } : before.split(" ");
			final String zone = SystemProperties.get("persist.sys.timezone", "GMT");
			if (!now[1].equals("-") && !now[1].equals(old[1]) && (before != null || zone.isEmpty() || zone.equals("GMT")))
				context.getSystemService(AlarmManager.class).setTimeZone(now[1]);
			if (!now[0].equals("-") && !now[0].equals(old[0]) &&
			    (before != null || SystemProperties.get("persist.sys.locale", "").isEmpty()))
				LocalePicker.updateLocales(new LocaleList(locale(now[0])));
			Settings.Global.putString(resolver, known, line);
			Log.i(TAG, "Region of the console: " + line + ", before: " + before);
		} catch (Exception | LinkageError e) {
			Log.w(TAG, "The console's region is not known", e);
		}
	}

	// "de" is de-DE and "zh-Hans" is zh-Hans-CN; only Chinese needs its script named
	private static Locale locale(String tag) {
		if (tag.equals("es-419")) return Locale.forLanguageTag("es-US");
		ULocale l = ULocale.addLikelySubtags(ULocale.forLanguageTag(tag));
		Locale.Builder b = new Locale.Builder().setLanguage(l.getLanguage()).setRegion(l.getCountry());
		if (l.getLanguage().equals("zh")) b.setScript(l.getScript());
		return b.build();
	}

	// '1' in this file: the picture is on a television (stage/control.c). Nobody turns that.
	private static final File DOCK = new File("/nx2/dock");
	private final Runnable readDock = () -> {
		try (RandomAccessFile f = new RandomAccessFile(DOCK, "r")) {
			boolean now = f.read() == '1';
			if (now == docked) return;
			docked = now;
			applyPolicy();
		} catch (Exception e) {
			Log.w(TAG, "Dock state unavailable", e);
		}
	};
	private void watchDock() {
		if (!DOCK.exists() || !NET.exists() || !START.exists()) {
			handler.postDelayed(this::watchDock, 1000);
			return;
		}
		dock = watch(DOCK, readDock);
		net = watch(NET, readNet);
		start = watch(START, readStart);
	}
	private FileObserver watch(File file, Runnable read) {
		FileObserver o = new FileObserver(file, FileObserver.MODIFY) {
			@Override public void onEvent(int event, String path) { handler.post(read); }
		};
		o.startWatching();
		read.run();
		return o;
	}

	// '0' in this file: the console finds no network by itself (stage/net.c), after sleep mode for instance.
	private static final File NET = new File("/nx2/net");
	private final Runnable readNet = () -> {
		try (RandomAccessFile f = new RandomAccessFile(NET, "r")) {
			boolean now = f.read() == '0';
			if (now == offline) return;
			offline = now;
			Log.i(TAG, "Console network " + (offline ? "missing" : "there"));
			if (offline) say(Toast.LENGTH_LONG, "The console has no Wi-Fi. HOME button, then System Settings > Internet");
		} catch (Exception e) {
			Log.w(TAG, "Network state unavailable", e);
		}
	};

	// '0' in this file: an app needs the memory of the start page (stage/front.c). The system UI holds the start page by
	// this service and would start it again at once. Switched off, nobody holds it, and switched on, the system UI takes
	// it again by itself. On the start page it is always on.
	private static final File START = new File("/nx2/start");
	private static final ComponentName HELD =
		new ComponentName("com.android.launcher3", "com.android.quickstep.TouchInteractionService");
	private boolean startUnwanted, startInFront = true;
	private final Runnable readStart = () -> {
		try (RandomAccessFile f = new RandomAccessFile(START, "r")) {
			startUnwanted = f.read() == '0';
			holdStart();
		} catch (Exception e) {
			Log.w(TAG, "Start page state unavailable", e);
		}
	};
	private void holdStart() {
		final int want = startUnwanted && !startInFront ? PackageManager.COMPONENT_ENABLED_STATE_DISABLED :
			PackageManager.COMPONENT_ENABLED_STATE_DEFAULT;
		try {
			final PackageManager pm = context.getPackageManager();
			if (pm.getComponentEnabledSetting(HELD) == want) return;
			pm.setComponentEnabledSetting(HELD, want, PackageManager.DONT_KILL_APP);
			// Android stops the service after a second, and after ten in the first minute, but judges the program
			// only when something else happens. The memory guard waits for that.
			handler.removeCallbacks(judge);
			if (want == PackageManager.COMPONENT_ENABLED_STATE_DISABLED)
				for (int ms : new int[] { 1200, 2500, 5000, 10500, 12000, 15000 }) handler.postDelayed(judge, ms);
			Log.i(TAG, "Start page " + (want == PackageManager.COMPONENT_ENABLED_STATE_DEFAULT ? "held" : "let go"));
		} catch (Exception | LinkageError e) {
			Log.w(TAG, "The start page cannot be held or let go", e);
		}
	}

	// The square button, or X on the controller, while the start page is not there: the system UI starts the page with this
	// extra (tools/disk/systemui_tile.py), and asks it for the overview as soon as it answers. Until then every
	// question starts it once more, and the next one comes from here.
	private static final String OVERVIEW = Intent.CATEGORY_HOME;
	private static final int PRODUCT = 5;     // ActivityInterceptorCallback's place for whoever builds the device
	private long overviewUntil;
	private final Runnable overview = () -> LocalServices.getService(StatusBarManagerInternal.class).toggleRecentApps();
	private final ActivityInterceptorCallback starts = new ActivityInterceptorCallback() {
		@Override public ActivityInterceptResult onInterceptActivityLaunch(ActivityInterceptorInfo info) {
			final Intent i = info.getIntent();
			if (!i.hasCategory(Intent.CATEGORY_HOME) || !i.getBooleanExtra(OVERVIEW, false)) return null;
			handler.post(() -> {
				final long now = SystemClock.uptimeMillis();
				if (now > overviewUntil + 2000) overviewUntil = now + 8000;      // a new wish, not an answer to our own question
				handler.removeCallbacks(overview);
				if (now < overviewUntil) handler.postDelayed(overview, 350);
			});
			return null;
		}
	};

	private final Runnable judge = () ->
		LocalServices.getService(ActivityManagerInternal.class).updateOomAdj(ActivityManagerInternal.OOM_ADJ_REASON_COMPONENT_DISABLED);

	// What is in front, for the memory guard: "1 " the start page, "2 " an app, "3 " a game, and whose it is
	private String front;
	private void publishFront() {
		handler.removeCallbacks(retryFront);
		if (front == null) return;
		try (RandomAccessFile channel = new RandomAccessFile("/nx2/front", "rw")) {
			final byte[] line = new byte[88];     // always as long, so that nobody reads half of two
			java.util.Arrays.fill(line, (byte) '\n');
			final byte[] text = front.getBytes(java.nio.charset.StandardCharsets.US_ASCII);
			System.arraycopy(text, 0, line, 0, Math.min(text.length, line.length - 1));
			channel.write(line);
		} catch (Exception e) {
			Log.w(TAG, "What is in front cannot be told", e);
			handler.postDelayed(retryFront, 2000);
		}
	}
	private final Runnable retryFront = this::publishFront;

	// The apps that did not come with the phone, for the memory guard (stage/front.h): '+' before those that the user lets
	// run in the background for ever, Android's own setting (battery use "unrestricted"), and '-' before the others
	private void publishApps() {
		handler.removeCallbacks(retryApps);
		try (RandomAccessFile channel = new RandomAccessFile("/nx2/apps", "rw")) {
			PowerManager power = context.getSystemService(PowerManager.class);
			StringBuilder always = new StringBuilder(), others = new StringBuilder();
			for (ApplicationInfo app : context.getPackageManager().getInstalledApplications(0)) {
				if ((app.flags & ApplicationInfo.FLAG_SYSTEM) != 0) continue;
				if (power.isIgnoringBatteryOptimizations(app.packageName)) always.append('+').append(app.packageName).append('\n');
				else others.append('-').append(app.packageName).append('\n');
			}
			final byte[] file = new byte[8000];     // always as long: what an earlier list had more goes with it
			java.util.Arrays.fill(file, (byte) '\n');
			final byte[] text = always.append(others).toString().getBytes(java.nio.charset.StandardCharsets.US_ASCII);
			System.arraycopy(text, 0, file, 0, Math.min(text.length, file.length - 1));
			channel.write(file);
			Log.i(TAG, "Installed apps for the memory guard: " + always.toString().replace('\n', ' '));
		} catch (Exception e) {
			Log.w(TAG, "The installed apps cannot be told", e);
			handler.postDelayed(retryApps, 2000);
		}
	}
	private final Runnable retryApps = this::publishApps;

	private void watchApps() {
		BroadcastReceiver changed = new BroadcastReceiver() {
			@Override public void onReceive(Context c, Intent what) {
				handler.removeCallbacks(retryApps);
				handler.postDelayed(retryApps, 500);
			}
		};
		context.registerReceiver(changed, new IntentFilter("android.os.action.POWER_SAVE_WHITELIST_CHANGED"), Context.RECEIVER_NOT_EXPORTED);
		IntentFilter packages = new IntentFilter(Intent.ACTION_PACKAGE_ADDED);
		packages.addAction(Intent.ACTION_PACKAGE_REMOVED);
		packages.addDataScheme("package");
		context.registerReceiver(changed, packages, Context.RECEIVER_NOT_EXPORTED);
		publishApps();
	}

	private void say(int length, String text) {
		if (hint != null) hint.cancel();
		hint = Toast.makeText(context, text, length);
		hint.show();
	}

	// Advertising measurement. Each question of a game's advertising kit started a Java program of
	// some 250 MiB, the memory guard ended it, and the kit asked again: six times during one game (run 0042).
	// Only these components of the package, the system needs the others.
	private void dropAdvertising() {
		final String name = "android.ext.services";
		final PackageManager pm = context.getPackageManager();
		try {
			PackageInfo info = pm.getPackageInfo(name, PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS |
				PackageManager.GET_PROVIDERS | PackageManager.MATCH_DISABLED_COMPONENTS |
				PackageManager.MATCH_DIRECT_BOOT_UNAWARE | PackageManager.MATCH_DIRECT_BOOT_AWARE);
			int off = 0;
			for (ComponentInfo[] list : new ComponentInfo[][] { info.services, info.receivers, info.providers }) {
				if (list == null) continue;
				for (ComponentInfo c : list) {
					ComponentName id = new ComponentName(name, c.name);
					if (c.processName == null || !c.processName.endsWith(".adservices") ||
					    pm.getComponentEnabledSetting(id) == PackageManager.COMPONENT_ENABLED_STATE_DISABLED) continue;
					pm.setComponentEnabledSetting(id, PackageManager.COMPONENT_ENABLED_STATE_DISABLED, PackageManager.DONT_KILL_APP);
					off++;
				}
			}
			Log.i(TAG, "Advertising components switched off: " + off);
		} catch (Exception | LinkageError e) {
			Log.e(TAG, "Cannot switch off advertising components", e);
		}
	}

	// Callbacks can arrive under the task manager lock. Resolve the visible
	// activity afterwards, coalescing task, focus and configuration updates.
	private final Runnable check = this::checkForeground;
	private void scheduleCheck() {
		if (!handler.hasCallbacks(check)) handler.post(check);
	}
	private final TaskStackListener tasks = new TaskStackListener() {
		@Override public void onTaskStackChanged() { scheduleCheck(); }
		@Override public void onTaskMovedToFront(ActivityManager.RunningTaskInfo info) { scheduleCheck(); }
		@Override public void onTaskFocusChanged(int id, boolean focused) { scheduleCheck(); }
	};

	@SuppressWarnings("deprecation")
	private void checkForeground() {
		try {
			List<ActivityManager.RunningTaskInfo> list =
				context.getSystemService(ActivityManager.class).getRunningTasks(1);
			ComponentName top = list.isEmpty() ? null : list.get(0).topActivity;
			if (top == null || top.equals(foreground)) return;
			ActivityInfo info = context.getPackageManager().getActivityInfo(top, 0);
			foreground = top;
			String next = info.applicationInfo.category == ApplicationInfo.CATEGORY_GAME ?
				top.getPackageName() : null;
			startInFront = HELD.getPackageName().equals(top.getPackageName());
			String now = (startInFront ? "1 " : next != null ? "3 " : "2 ") + top.getPackageName();
			if (!now.equals(front)) {
				front = now;
				publishFront();
				holdStart();
			}
			if (java.util.Objects.equals(next, game)) return;
			game = next;
			publishControls();
			Log.i(TAG, "Game mode " + (game == null ? "OFF" : "ON " + game) +
				", requested=" + info.screenOrientation);
			if (game != null) {
				say(Toast.LENGTH_SHORT, "Game mode on");
			} else {
				if (hint != null) hint.cancel();
				hint = null;
			}
		} catch (Exception | LinkageError e) {
			Log.e(TAG, "Cannot update game mode", e);
		}
	}

	private int sent = -1;
	private final Runnable retuneGestures = () -> {
		try {
			RotationRefresh.tuneGestures(WindowManagerGlobal.getWindowManagerService());
		} catch (Exception | LinkageError e) {
			Log.w(TAG, "Cannot tune gesture thresholds", e);
		}
	};
	private final DisplayManager.DisplayListener display = new DisplayManager.DisplayListener() {
		@Override public void onDisplayAdded(int id) {}
		@Override public void onDisplayRemoved(int id) {}
		@Override public void onDisplayChanged(int id) {
			if (id == 0) {
				publishControls();
				retuneGestures.run();
				handler.removeCallbacks(retuneGestures);
				handler.postDelayed(retuneGestures, 250);
			}
		}
	};

	private void publishControls() {
		handler.removeCallbacks(retryControls);
		try {
			// also without a game: the pointer goes where the stick points (stage/control.c)
			int state = (game == null ? 5 : 1) +
				context.getSystemService(DisplayManager.class).getDisplay(0).getRotation();
			if (state == sent) return;
			try (RandomAccessFile channel = new RandomAccessFile("/nx2/game", "rw")) {
				channel.write(state);
			}
			sent = state;
			Log.i(TAG, "Game controls " + state);
		} catch (Exception e) {
			Log.w(TAG, "Game controls unavailable", e);
			handler.postDelayed(retryControls, 2000);
		}
	}

	private final Runnable retryControls = this::publishControls;

	private void publishInputMode() {
		handler.removeCallbacks(retryInputMode);
		try {
			int mode = Settings.Global.getInt(resolver, INPUT_MODE, 0);
			if (mode < 0 || mode > 2) mode = 0;
			int prev = sentInput;
			if (mode == prev) return;
			try (RandomAccessFile channel = new RandomAccessFile("/nx2/input", "rw")) {
				channel.write(mode);
			}
			sentInput = mode;
			Log.i(TAG, "Input mode " + mode);
			if (prev >= 0) {
				say(Toast.LENGTH_SHORT, mode == 1 ? "Input: touch only"
					: mode == 2 ? "Input: controller + touch" : "Input: controller only");
			}
		} catch (Exception e) {
			Log.w(TAG, "Input mode channel unavailable", e);
			handler.postDelayed(retryInputMode, 2000);
		}
	}

	private final Runnable retryInputMode = this::publishInputMode;

	private void applyPolicy() {
		try {
			boolean auto = Settings.System.getInt(resolver, toggle, 1) != 0;
			IWindowManager wm = WindowManagerGlobal.getWindowManagerService();
			// IF_NO_AUTO_ROTATION tests hardware support, not the user's switch.
			wm.setFixedToUserRotation(0, auto ? IWindowManager.FIXED_TO_USER_ROTATION_DISABLED :
				IWindowManager.FIXED_TO_USER_ROTATION_ENABLED);
			// This display is 606 dp wide, which Android takes for a tablet and does
			// not turn for an app that wants to stand upright. Held in the hands the
			// console is a phone: whatever an app asks for counts, and from before it
			// starts. Allowed only once a game was in front, it came too late, and
			// the game stayed as small as it was measured for the display across.
			wm.setIgnoreOrientationRequest(0, !auto || docked);
			RotationRefresh.refresh(wm);
			String tuned = RotationRefresh.tuneGestures(wm);
			Log.i(TAG, "Auto rotation " + auto + ", docked " + docked + ", display " + wm.getDefaultDisplayRotation() + ", gestures " + tuned);
		} catch (Exception | LinkageError e) {
			Log.e(TAG, "Cannot apply display policy", e);
		}
	}
}
