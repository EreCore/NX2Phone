#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: CC0-1.0
# A short piece to check the sound: 48 kHz, 16 bit, stereo, 14 seconds. First a tone on the left, one on the right, then a
# small sequence of chords. Computed, not recorded, so nobody else has rights to it.
# Project maintainer: EreCore (Dean Schroeder)
#   test_tone.py <target.wav>
import array
import math
import sys
import wave

R = 48000
l, r = array.array("d", bytes(8 * 14 * R)), array.array("d", bytes(8 * 14 * R))


def tone(offs, duration, hz, volume=0.2, page=0.0):
	n, a = int(duration * R), int(offs * R)
	w = 2 * math.pi * hz / R
	for i in range(n):
		h = min(1.0, i / 480) * math.exp(-2.2 * i / n) * min(1.0, (n - i) / 2400)
		x = volume * h * (math.sin(w * i) + 0.35 * math.sin(2 * w * i) + 0.12 * math.sin(3 * w * i))
		l[a + i] += x * min(1.0, 1.0 - page)
		r[a + i] += x * min(1.0, 1.0 + page)


N = {n: 440.0 * 2 ** ((i - 9) / 12) for i, n in enumerate("C Cis D Dis E F Fis G Gis A B H".split())}
tone(0.0, 0.9, 660, 0.35, -1.0)
tone(1.0, 0.9, 880, 0.35, 1.0)
for i, (chord, melody) in enumerate((("A C E", "E A C E"), ("F A C", "F A C A"), ("C E G", "G C E G"), ("G H D", "D G H D")) * 2):
	offs = 2.2 + 1.4 * i
	for n in chord.split():
		tone(offs, 1.6, N[n] / 2, 0.11)
	for k, n in enumerate(melody.split()):
		tone(offs + 0.35 * k, 0.6, N[n] * 2, 0.13, 0.4 if k % 2 else -0.4)
volume = 0.8 / max(max(map(abs, l)), max(map(abs, r)))
s = array.array("h", (int(32767 * volume * x) for p in zip(l, r) for x in p))
with wave.open(sys.argv[1], "wb") as f:
	f.setparams((2, 2, R, 0, "NONE", ""))
	f.writeframes(s.tobytes())
print(f"Test tone: {len(s) // 2 / R:.0f} s")
