// SPDX-License-Identifier: GPL-2.0-or-later
// AOT execution and signal-free exception test program for NX2Phone ART (WP23).
// Project maintainer: EreCore (Dean Schroeder)

public final class Hello {
	static volatile Box maybeBox = null;
	static volatile int[] maybeArray = null;
	static volatile int badIndexHigh = 5;
	static volatile int badIndexLow = -1;
	static volatile int maxDepth = 0;

	static final class Box {
		int value;

		Box(int value) {
			this.value = value;
		}

		int doubled() {
			return value * 2;
		}
	}

	private static int computeSum(int n) {
		int sum = 0;
		for (int i = 1; i <= n; i++) {
			sum += (i * 3) ^ (i >>> 1);
		}
		return sum;
	}

	private static int testNullField() {
		Box b = maybeBox;
		return b.value;
	}

	private static int testNullCall() {
		Box b = maybeBox;
		return b.doubled();
	}

	private static int testNullArrayLen() {
		int[] a = maybeArray;
		return a.length;
	}

	private static int testArrayRead(int[] arr, int idx) {
		return arr[idx];
	}

	private static int recurse(int depth, int[] scratch) {
		if (depth > maxDepth) {
			maxDepth = depth;
		}
		// Keep local state live across the recursive call so each call allocates a real frame.
		int a = scratch[depth & 3] + depth;
		int b = a ^ 0x5a5a5a5a;
		int next = recurse(depth + 1, scratch);
		return next + (a & 1) + (b & 1);
	}

	private static int testGcAndLos() {
		byte[] keep = new byte[64 * 1024];
		keep[0] = 42;
		keep[keep.length - 1] = 99;
		int acc = 0;
		for (int i = 0; i < 128; i++) {
			byte[] tmp = new byte[4096];
			tmp[0] = (byte) i;
			acc += tmp[0];
		}
		for (int i = 0; i < 8; i++) {
			// >= 32 KiB allocations exercise FreeListSpace (LOS) lazy mprotect commit/release.
			byte[] large = new byte[48 * 1024];
			large[0] = (byte) (i + 1);
			acc += large[0];
		}
		System.gc();
		if (keep[0] != 42 || keep[keep.length - 1] != 99) {
			throw new AssertionError("Survivor corrupted across GC");
		}
		return acc;
	}

	private static String readUptime() {
		try (java.io.FileInputStream in = new java.io.FileInputStream("/proc/uptime")) {
			byte[] buf = new byte[64];
			int n = in.read(buf);
			if (n > 0) {
				String s = new String(buf, 0, n);
				int sp = s.indexOf(' ');
				return sp > 0 ? s.substring(0, sp) : s.trim();
			}
		} catch (Exception ignored) {
		}
		return "";
	}

	private static void dumpFile(String src, String dst) throws Exception {
		try (java.io.FileInputStream in = new java.io.FileInputStream(src);
		     java.io.FileOutputStream out = new java.io.FileOutputStream(dst)) {
			byte[] buf = new byte[8192];
			int n;
			while ((n = in.read(buf)) > 0) {
				out.write(buf, 0, n);
			}
		}
	}

	public static void main(String[] args) throws Exception {
		String readyPath = null;
		String goPath = null;
		String mapsOut = null;
		for (int i = 0; i < args.length; i++) {
			if ("--uptime".equals(args[i])) {
				System.out.println("MAIN_UPTIME=" + readUptime());
			} else if ("--barrier".equals(args[i]) && i + 3 < args.length) {
				readyPath = args[i + 1];
				goPath = args[i + 2];
				mapsOut = args[i + 3];
				i += 3;
			}
		}
		int sum = computeSum(1000);
		if (sum != 1511632) {
			throw new AssertionError("Unexpected checksum: " + sum);
		}
		System.out.println("HELLO_OK sum=" + sum);

		// 1. NullPointerException: field load, virtual invoke, and array length.
		int npeCaught = 0;
		try {
			int v = testNullField();
			throw new AssertionError("Expected NPE on field load, got " + v);
		} catch (NullPointerException e) {
			npeCaught++;
		}
		try {
			int v = testNullCall();
			throw new AssertionError("Expected NPE on virtual invoke, got " + v);
		} catch (NullPointerException e) {
			npeCaught++;
		}
		try {
			int v = testNullArrayLen();
			throw new AssertionError("Expected NPE on array length, got " + v);
		} catch (NullPointerException e) {
			npeCaught++;
		}
		if (npeCaught != 3) {
			throw new AssertionError("Expected 3 NPEs, got " + npeCaught);
		}
		System.out.println("NPE_OK count=" + npeCaught);

		// 2. ArrayIndexOutOfBoundsException: high bound and negative bound.
		int[] arr = new int[] { 10, 20, 30, 40, 50 };
		int aioobeCaught = 0;
		try {
			int v = testArrayRead(arr, badIndexHigh);
			throw new AssertionError("Expected AIOOBE on high index, got " + v);
		} catch (ArrayIndexOutOfBoundsException e) {
			aioobeCaught++;
		}
		try {
			int v = testArrayRead(arr, badIndexLow);
			throw new AssertionError("Expected AIOOBE on negative index, got " + v);
		} catch (ArrayIndexOutOfBoundsException e) {
			aioobeCaught++;
		}
		if (aioobeCaught != 2) {
			throw new AssertionError("Expected 2 AIOOBEs, got " + aioobeCaught);
		}
		System.out.println("AIOOBE_OK count=" + aioobeCaught);

		// 3. StackOverflowError via deep recursion (explicit stack_end check).
		int soeCaught = 0;
		int[] scratch = new int[] { 3, 5, 7, 11 };
		try {
			int v = recurse(1, scratch);
			throw new AssertionError("Expected SOE, got " + v);
		} catch (StackOverflowError e) {
			soeCaught++;
		}
		if (soeCaught != 1 || maxDepth < 50) {
			throw new AssertionError("Invalid SOE result: caught=" + soeCaught + " depth=" + maxDepth);
		}
		System.out.println("SOE_OK depth=" + maxDepth);

		// 4. CMS + RosAlloc + FreeListSpace GC check.
		int gcAcc = testGcAndLos();
		System.out.println("GC_OK acc=" + gcAcc);

		if (readyPath != null && goPath != null && mapsOut != null) {
			// Keep a private live object across the barrier to verify cross-process isolation.
			byte[] sentinel = new byte[4096];
			sentinel[0] = 0x5a;
			sentinel[4095] = 0x3c;
			dumpFile("/proc/self/maps", mapsOut);
			try (java.io.FileOutputStream out = new java.io.FileOutputStream(readyPath)) {
				out.write('R');
			}
			try (java.io.FileInputStream in = new java.io.FileInputStream(goPath)) {
				in.read();
			}
			if (sentinel[0] != 0x5a || sentinel[4095] != 0x3c || computeSum(1000) != 1511632) {
				throw new AssertionError("Post-barrier state corrupted");
			}
		}

		System.out.println("ALL_OK");
	}
}
