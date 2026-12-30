// SPDX-License-Identifier: GPL-2.0-or-later
// Project maintainer: EreCore (Dean Schroeder)
package nx2phone.speed;

import android.app.Activity;
import android.os.Bundle;
import android.os.SystemClock;
import android.util.Log;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Function;
import java.util.function.Predicate;

/**
 * What an app does all day, and how long it takes (build.sh). There is no JIT here: an app runs as fast as it was translated,
 * and how it is translated also decides how much memory it takes. Each task is done several times, and the best one counts.
 */
public final class Speed extends Activity {
	private static final String TAG = "NX2SPEED";
	private volatile long sink;

	private interface Task { long run(); }

	@Override public void onCreate(Bundle state) {
		super.onCreate(state);
		new Thread(() -> {
			StringBuilder all = new StringBuilder();
			measure(all, "small_calls", this::smallCalls);
			measure(all, "medium_calls", this::mediumCalls);
			measure(all, "lambdas", this::lambdas);
			measure(all, "sorting", this::sorting);
			measure(all, "maps", this::maps);
			measure(all, "text", this::text);
			measure(all, "numbers", this::numbers);
			Log.i(TAG, "done" + all);
			finish();
		}, "speed").start();
	}

	private void measure(StringBuilder all, String name, Task task) {
		long best = Long.MAX_VALUE;
		for (int i = 0; i < 6; i++) {
			long t = SystemClock.elapsedRealtimeNanos();
			sink += task.run();
			best = Math.min(best, SystemClock.elapsedRealtimeNanos() - t);
		}
		all.append(' ').append(name).append('=').append(best / 10000 / 100.0);
	}

	/* getters and setters: these are copied into their callers either way */
	private static final class Point {
		private int x, y;
		int getX() { return x; }
		int getY() { return y; }
		void setX(int v) { x = v; }
		void setY(int v) { y = v; }
	}

	private long smallCalls() {
		Point p = new Point();
		for (int i = 0; i < 4000000; i++) {
			p.setX(p.getX() + i);
			p.setY(p.getY() ^ p.getX());
		}
		return p.getY();
	}

	/* a dozen to thirty instructions: these are what is copied or not */
	private static int clamp(int v, int low, int high) { return v < low ? low : v > high ? high : v; }
	private static int mix(int a, int b) { int r = a * 31 + b; r ^= r >>> 13; r *= 0x5bd1e995; return r ^ r >>> 15; }
	private static int blend(int a, int b, int t) {
		int red = ((a >> 16 & 255) * (256 - t) + (b >> 16 & 255) * t) >> 8, green = ((a >> 8 & 255) * (256 - t) + (b >> 8 & 255) * t) >> 8;
		return red << 16 | green << 8;
	}

	private long mediumCalls() {
		int s = 1;
		for (int i = 0; i < 3000000; i++) s = blend(mix(s, i), clamp(s, -i, i), i & 255) + mix(i, s);
		return s;
	}

	private long lambdas() {
		Function<Integer, Integer> add = v -> v + 3, twice = v -> v * 2, both = add.andThen(twice).andThen(add);
		Predicate<Integer> even = v -> (v & 1) == 0, some = even.negate().or(v -> v % 3 == 0);
		long s = 0;
		for (int i = 0; i < 400000; i++) {
			Integer v = both.apply(i);
			if (some.test(v)) s += v;
		}
		return s;
	}

	private long sorting() {
		List<Integer> list = new ArrayList<>();
		for (int i = 0; i < 60000; i++) list.add(mix(i, 7));
		list.sort((a, b) -> Integer.compare(clamp(a, -1 << 30, 1 << 30), clamp(b, -1 << 30, 1 << 30)));
		return list.get(100);
	}

	private long maps() {
		Map<String, Integer> map = new HashMap<>();
		for (int i = 0; i < 40000; i++) map.merge("key" + mix(i, 3) % 5000, 1, Integer::sum);
		long s = 0;
		for (Map.Entry<String, Integer> e : map.entrySet()) s += e.getKey().length() * e.getValue();
		return s;
	}

	private long text() {
		StringBuilder b = new StringBuilder();
		for (int i = 0; i < 20000; i++) b.append(i).append(i % 7 == 0 ? "\n" : ",");
		long s = 0;
		for (String line : b.toString().split("\n"))
			for (String word : line.split(","))
				if (!word.isEmpty()) s += Integer.parseInt(word.trim());
		return s;
	}

	private long numbers() {
		double[] a = new double[160 * 160], c = new double[160 * 160];
		for (int i = 0; i < a.length; i++) a[i] = i % 97;
		for (int i = 0; i < 160; i++)
			for (int k = 0; k < 160; k++) {
				double v = a[i * 160 + k];
				for (int j = 0; j < 160; j++) c[i * 160 + j] += v * a[k * 160 + j];
			}
		return (long) c[12345];
	}
}
