#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# The start animation. A light draws a phone and goes round it while Android starts. Then the phone turns, gets two
# grips and becomes our icon. Project maintainer: EreCore (Dean Schroeder)
#   animation.py <font.ttf> <start.ani> [folder for single pictures as PNG]
#
# The program plays it itself (stage/animation.c), from a thread of its own. Android's own service for that fought with the
# start for the cores and stuttered, and Android loaded the home screen only when it was over.
#
# Each picture becomes the part that is not black, at its place on 1280 x 720, packed with LZ4.
# The file: head, an entry for each picture, then the packed pictures. All as stage/animation.c reads it.
import concurrent.futures
import ctypes
import ctypes.util
import math
import struct
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFont

WIDTH, HEIGHT = 1280, 720
HEAD, ENTRY = struct.Struct("<8s6I"), struct.Struct("<4H2I")
ROUND = 96                                   # pictures for one time round, 60 a second
END = 104                                    # pictures until the sign is complete
AREA = (300, 130, 980, 590)                  # nothing is drawn outside of it
FINE = 4                                     # drawn this much larger, then made smaller
CENTRE = (640, 318)
LINE = 5
GREEN, GREEN_LOW, LIGHT, DIM = (47, 208, 122), (22, 150, 84), (255, 255, 255), (74, 84, 80)
lz4 = ctypes.CDLL(ctypes.util.find_library("lz4") or "liblz4.so.1")


def ease(n, begin, length):
	"""0 before begin, 1 after its length, softly in between"""
	t = min(max((n - begin) / length, 0), 1)
	return t * t * (3 - 2 * t)


def mix(a, b, t):
	return tuple(round(x + (y - x) * t) for x, y in zip(a, b))


def outline(wide, high, r, turn, steps=1440):
	"""points on the edge of a rounded rectangle, clockwise from the middle of its lower side, turned by an angle"""
	sides = [(wide / 2 - r, "l"), (math.pi * r / 2, 0), (high - 2 * r, "l"), (math.pi * r / 2, 1), (wide - 2 * r, "l"),
	         (math.pi * r / 2, 2), (high - 2 * r, "l"), (math.pi * r / 2, 3), (wide / 2 - r, "l")]
	total, points, c, s = sum(x for x, _ in sides), [], math.cos(turn), math.sin(turn)
	for k in range(steps):
		way = total * k / steps
		for i, (length, kind) in enumerate(sides):
			if way <= length or i == len(sides) - 1:
				break
			way -= length
		x0, y0 = wide / 2 - r, high / 2 - r
		if kind == "l":
			x, y = ((-way, high / 2), (-wide / 2, y0 - way), (way - x0, -high / 2), (wide / 2, way - y0), (x0 - way, high / 2))[i // 2]
		else:
			a = math.pi / 2 + kind * math.pi / 2 + way / r
			mx, my = ((-x0, y0), (-x0, -y0), (x0, -y0), (x0, y0))[kind]
			x, y = mx + r * math.cos(a), my + r * math.sin(a)
		points.append((x * c - y * s, x * s + y * c))
	return points


class Canvas:
	def __init__(self):
		self.b = Image.new("RGB", ((AREA[2] - AREA[0]) * FINE, (AREA[3] - AREA[1]) * FINE))
		self.d = ImageDraw.Draw(self.b)

	def at(self, x, y):
		return (CENTRE[0] + x - AREA[0]) * FINE, (CENTRE[1] + y - AREA[1]) * FINE

	def dots(self, points, colours, r):
		for (x, y), colour in zip(points, colours):
			px, py = self.at(x, y)
			self.d.ellipse((px - r * FINE, py - r * FINE, px + r * FINE, py + r * FINE), fill=colour)

	def laid_over(self, shape, colours, light=1.0):
		"""a shape (a mask) in a gradient from top to bottom"""
		box = shape.getbbox()
		if box and light > 0:
			ramp = Image.linear_gradient("L").resize((box[2] - box[0], box[3] - box[1]))
			fill = Image.composite(Image.new("RGB", ramp.size, colours[1]), Image.new("RGB", ramp.size, colours[0]), ramp)
			self.b.paste(fill, box[:2], shape.crop(box).point(lambda v: round(v * light)))

	def mask(self):
		m = Image.new("L", self.b.size)
		return m, ImageDraw.Draw(m)


def head(c, high):
	"""the robot's head: half a circle, two eyes, two antennas. From work created and shared by Google, CC BY 3.0"""
	m, d = c.mask()
	r, low = 62, 42 + high
	x0, y0 = c.at(-r, low - r)
	x1, y1 = c.at(r, low + r)
	d.pieslice((x0, y0, x1, y1), 180, 360, fill=255)
	for s in (-1, 1):
		a, b = c.at(s * 30, low - 50), c.at(s * 45, low - 76)
		d.line((*a, *b), fill=255, width=6 * FINE)
		for x, y in (a, b):
			d.ellipse((x - 3 * FINE, y - 3 * FINE, x + 3 * FINE, y + 3 * FINE), fill=255)
		x, y = c.at(s * 27, low - 25)
		d.ellipse((x - 6 * FINE, y - 6 * FINE, x + 6 * FINE, y + 6 * FINE), fill=0)
	return m


def picture(n, font):
	"""first once round, drawing; then round and round; then the end"""
	c = Canvas()
	if n < 2 * ROUND:
		points, k = outline(172, 292, 26, 0), n % ROUND
		steps, first = len(points), n < ROUND
		where, tail = steps * k // ROUND, steps * 30 // 100
		rise = min(n / 14, 1) if first else 1
		drawn = [DIM if not first or i <= where else None for i in range(steps)]
		c.dots([p for p, f in zip(points, drawn) if f], [mix((0, 0, 0), f, rise) for f in drawn if f], LINE / 2)
		for back in range(tail, -1, -1):
			if first and back > where:
				continue
			t = (1 - back / tail) ** 1.6
			colour = mix(DIM, mix(GREEN, LIGHT, max(0, t * 3 - 2)), t)
			c.dots([points[(where - back) % steps]], [mix((0, 0, 0), colour, rise)], LINE / 2 + 0.9 * t ** 6)
	else:
		n -= 2 * ROUND
		turn, open_, filled = ease(n, 16, 34), ease(n, 46, 22), ease(n, 42, 20)
		wide, high = 292 + (232 - 292) * open_, 172 + (200 - 172) * open_
		points = outline(wide, high, 26 - 4 * open_, math.pi / 2 * (turn - 1), 1440)
		# the way round begins below, wherever that is now: the light spreads from there to all sides
		steps, spread = len(points), ease(n, 0, 20)
		begin = round(steps / 4 * 1)
		colours = []
		for i in range(steps):
			back = (begin - i) % steps / steps
			t = max((1 - back / 0.3), 0) ** 1.6
			start = mix(DIM, mix(GREEN, LIGHT, max(0, t * 3 - 2)), t)
			colours.append(mix(mix(start, LIGHT, spread), GREEN, filled))
		if open_ > 0:
			m, d = c.mask()
			for s in (-1, 1):
				inner = s * (wide / 2 + 9)
				outer = inner + s * 66 * open_
				a, b = sorted((inner, outer))
				if b - a > 4:
					r = min(44, b - a) * FINE
					corners = (s < 0, s > 0, s > 0, s < 0)
					d.rounded_rectangle((*c.at(a, -100), *c.at(b, 100)), r, fill=255, corners=corners)
			for s, y in ((-1, -46), (1, 46)):
				x, y = c.at(s * (wide / 2 + 9 + 34), y)
				r = 12 * FINE * ease(n, 60, 12)
				if r > 0:
					d.ellipse((x - r, y - r, x + r, y + r), fill=0)
			c.laid_over(m, (LIGHT, (206, 212, 210)), open_)
		c.dots(points, colours, LINE / 2)
		if filled > 0:
			m, d = c.mask()
			d.polygon([c.at(x, y) for x, y in points], fill=255)
			c.laid_over(m, (GREEN, GREEN_LOW), filled)
		up = ease(n, 60, 24)
		if up > 0:
			inside, d = c.mask()
			d.polygon([c.at(x, y) for x, y in points], fill=255)
			c.laid_over(ImageChops.multiply(head(c, 60 * (1 - up)), inside), (LIGHT, (228, 244, 235)), up)
		word = ease(n, 70, END - 71)
		if word > 0:
			m, d = c.mask()
			f = ImageFont.truetype(font, 40 * FINE)
			try:
				f.set_variation_by_axes([{b"Weight": 700, "Weight": 700}.get(a["name"], a["default"]) for a in f.get_variation_axes()])
			except OSError:
				pass                    # a font with a single weight
			letters, gap = "NX2PHONE", 5 * FINE
			long_ = sum(f.getlength(z) for z in letters) + gap * (len(letters) - 1)
			x, y = c.at(0, 172 + 10 * (1 - word))
			x -= long_ / 2
			for z in letters:
				d.text((x, y), z, font=f, fill=255, anchor="ls")
				x += f.getlength(z) + gap
			c.laid_over(m, (LIGHT, LIGHT), word)
	small = c.b.resize((AREA[2] - AREA[0], AREA[3] - AREA[1]), Image.LANCZOS)
	small = small.point(lambda v: 0 if v < 5 else v)          # what nobody sees does not have to be stored
	room = Image.new("RGB", (WIDTH, HEIGHT))
	room.paste(small, AREA[:2])
	return room


def packed(job):
	n, font, folder = job
	room = picture(n, font)
	if folder:
		room.save(f"{folder}/{n:03}.png")
	x0, y0, x1, y1 = room.getbbox() or (WIDTH // 2, HEIGHT // 2, WIDTH // 2 + 1, HEIGHT // 2 + 1)
	raw = room.crop((x0, y0, x1, y1)).convert("RGBA").tobytes()
	buffer = ctypes.create_string_buffer(lz4.LZ4_compressBound(len(raw)))
	length = lz4.LZ4_compress_HC(raw, buffer, len(raw), len(buffer), 12)
	back = ctypes.create_string_buffer(len(raw))
	if length <= 0 or lz4.LZ4_decompress_safe(buffer, back, length, len(raw)) != len(raw) or back.raw != raw:
		raise SystemExit(f"picture {n}: cannot be packed")
	return x0, y0, x1 - x0, y1 - y0, buffer.raw[:length]


def main(font, dest, folder=None):
	count = 2 * ROUND + END
	with concurrent.futures.ProcessPoolExecutor() as pool:
		pictures = list(pool.map(packed, ((n, font, folder) for n in range(count)), chunksize=4))
	offs = HEAD.size + count * ENTRY.size
	with open(dest, "wb") as f:
		f.write(HEAD.pack(b"NX2ANIM1", count, ROUND, 2 * ROUND, count - 1, max(w * h * 4 for _, _, w, h, _ in pictures),
		                  offs + sum(len(d) for *_, d in pictures)))
		for x, y, w, h, d in pictures:
			f.write(ENTRY.pack(x, y, w, h, offs, len(d)))
			offs += len(d)
		for *_, d in pictures:
			f.write(d)
	print(f"Start animation: {count} pictures, loop {ROUND}-{2 * ROUND - 1}, {offs / 1048576:.1f} MiB")


if __name__ == "__main__":
	main(*sys.argv[1:4])
