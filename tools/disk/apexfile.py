# SPDX-License-Identifier: GPL-2.0-or-later
# Reads one APEX module (.apex, or .capex with the module compressed inside) and checks the
# file system in it against its signature and hash tree.
# Project maintainer: EreCore (Dean Schroeder)
import hashlib
import io
import struct
import zipfile

LIMIT = 512 << 20
COLUMNS = ("name", "version", "file", "size", "packed", "payload", "filesystem", "dm_verity", "algorithm", "key_sha256",
           "bootstrap", "without_code", "provides_libraries", "needs_libraries", "jni_libraries")
# algorithm type of vbmeta -> hash, bytes of the RSA signature, DER prefix of PKCS#1 v1.5
_SHA256 = bytes.fromhex("3031300d060960864801650304020105000420")
_SHA512 = bytes.fromhex("3051300d060960864801650304020305000440")
ALGO = {1: ("sha256", 256, _SHA256), 2: ("sha256", 512, _SHA256), 3: ("sha256", 1024, _SHA256),
        4: ("sha512", 256, _SHA512), 5: ("sha512", 512, _SHA512), 6: ("sha512", 1024, _SHA512)}


class Failure(Exception):
	pass


def fields(b):
	"""(number, value) of a protobuf message, enough for the manifest: numbers and byte strings."""
	i = 0

	def number():
		nonlocal i
		x = s = 0
		while True:
			if i >= len(b) or s > 63:
				raise Failure("manifest cut off")
			c = b[i]
			i += 1
			x |= (c & 127) << s
			if c < 128:
				return x
			s += 7

	while i < len(b):
		k = number()
		if k & 7 == 0:
			yield k >> 3, number()
		elif k & 7 == 2:
			n = number()
			if n > len(b) - i:
				raise Failure("manifest cut off")
			yield k >> 3, b[i:i + n]
			i += n
		else:
			raise Failure(f"manifest: kind of field {k & 7}")


def _get(z, name):
	i = z.getinfo(name)
	if i.file_size > LIMIT:
		raise Failure(f"{name}: {i.file_size} bytes, that is no usual module")
	b = z.read(i)  # compares the CRC-32
	if len(b) != i.file_size:
		raise Failure(f"{name}: cut off")
	return b


def hash_tree(b, n, block, algo, salt):
	"""Root digest of a dm-verity tree over the first n bytes, and the tree as it lies on disk (top level first)."""
	total = len(hashlib.new(algo).digest())
	width = 1
	while width < total:
		width *= 2
	filler = b"\0" * (width - total)
	head_part = hashlib.new(algo, salt)
	layers = []
	data = memoryview(b)[:n]
	while True:
		parts = []
		for i in range(0, len(data), block):
			h = head_part.copy()
			h.update(data[i:i + block])
			parts.append(h.digest())
			parts.append(filler)
		if len(data) <= block:
			return parts[0], b"".join(reversed(layers))
		e = b"".join(parts)
		e += b"\0" * (-len(e) % block)
		layers.append(e)
		data = memoryview(e)


def check_avb(b, secret):
	"""Checks footer, signature and hash tree of a payload. Returns root digest and algorithm, or raises."""
	if len(b) < 64 or b[-64:-60] != b"AVBf":
		raise Failure("payload without an AVB footer")
	_, _, large, offs, n = struct.unpack_from(">IIQQQ", b, len(b) - 60)
	if n < 256 or offs + n > len(b) - 64 or large > offs:
		raise Failure("AVB footer is unusable")
	v = memoryview(b)[offs:offs + n]
	if v[:4] != b"AVB0":
		raise Failure("vbmeta is missing")
	n_auth, n_aux, which = struct.unpack_from(">QQI", v, 12)
	h_start, h_n, s_start, s_n, k_start, k_n, _, _, d_start, d_n = struct.unpack_from(">10Q", v, 32)
	auth, aux = v[256:256 + n_auth], v[256 + n_auth:256 + n_auth + n_aux]
	if len(auth) != n_auth or len(aux) != n_aux or which not in ALGO:
		raise Failure(f"vbmeta is unusable or has no signature (algorithm {which})")
	hashname, n_rsa, head_part = ALGO[which]
	h = hashlib.new(hashname, v[:256])
	h.update(aux)
	if bytes(auth[h_start:h_start + h_n]) != h.digest():
		raise Failure("the checksum of vbmeta is wrong")
	key = bytes(aux[k_start:k_start + k_n])
	if key != secret:
		raise Failure("the keys in vbmeta and apex_pubkey differ")
	bits, = struct.unpack_from(">I", key, 0)
	module = int.from_bytes(key[8:8 + bits // 8], "big")
	sig = bytes(auth[s_start:s_start + s_n])
	if bits // 8 != n_rsa or len(sig) != n_rsa:
		raise Failure("the signature has the wrong length")
	expected = b"\0\1" + b"\xff" * (n_rsa - 3 - len(head_part) - h.digest_size) + b"\0" + head_part + h.digest()
	if pow(int.from_bytes(sig, "big"), 65537, module).to_bytes(n_rsa, "big") != expected:
		raise Failure("the signature of vbmeta is wrong")
	i, desc = 0, aux[d_start:d_start + d_n]
	while i + 16 <= len(desc):
		tag, next_at = struct.unpack_from(">QQ", desc, i)
		if tag == 1:
			d = desc[i + 16:i + 16 + next_at]
			_, n_picture, b_start, b_n, db, hb = struct.unpack_from(">IQQQII", d, 0)
			algo = bytes(d[56:88]).rstrip(b"\0").decode("ascii")
			n_name, n_salt, n_root = struct.unpack_from(">III", d, 88)
			o = 164 + n_name  # after the flags and 60 reserved bytes
			salt, root = bytes(d[o:o + n_salt]), bytes(d[o + n_salt:o + n_salt + n_root])
			if db != hb or algo not in ("sha256", "sha512", "sha1") or n_picture > len(b) or b_start + b_n > len(b):
				raise Failure("hash tree is unusable")
			actual, tree = hash_tree(b, n_picture, db, algo, salt)
			if actual != root:
				raise Failure("the hash tree does not fit the contents")
			if bytes(memoryview(b)[b_start:b_start + b_n]) != tree:
				raise Failure("the stored hash tree differs from the computed one")
			return root.hex(), f"{hashname}-rsa{bits}"
		i += 16 + next_at
	raise Failure("vbmeta without a hash tree")


class Apex:
	def __init__(self, where):
		self.where = where
		try:
			with zipfile.ZipFile(where) as z:
				self.n_bytes = z.fp.seek(0, 2)
				self.packed = "original_apex" in z.namelist()
				if self.packed:
					outside = _get(z, "apex_manifest.pb")
					inside = _get(z, "original_apex")
					with zipfile.ZipFile(io.BytesIO(inside)) as y:
						self._read(y)
				else:
					outside = None
					self._read(z)
			m = {}
			for k, x in fields(self.manifest_raw):
				m.setdefault(k, []).append(x)
			self.name = m[1][0].decode("ascii")
			if not self.name or any(c not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-" for c in self.name) \
			   or self.name.startswith("."):
				raise Failure(f"name {self.name!r} is not allowed")
			self.version = m.get(2, [0])[0]
			self.m = m
			self.root, self.algo = check_avb(self.payload, self.secret)
			if self.packed:
				a = dict(fields(outside))
				expected = dict(fields(a.get(12, b""))).get(1, b"").decode("ascii")
				if a.get(1, b"").decode("ascii") != self.name or a.get(2, 0) != self.version or expected != self.root:
					raise Failure("the packed module contains something else than its manifest says")
		except (Failure, KeyError, zipfile.BadZipFile, struct.error, UnicodeDecodeError) as e:
			raise Failure(f"{where}: {type(e).__name__}: {e}") from None

	def _read(self, z):
		self.payload = _get(z, "apex_payload.img")
		self.secret = _get(z, "apex_pubkey")
		self.manifest_raw = _get(z, "apex_manifest.pb")

	def line(self, where, features):
		m = self.m
		listing = lambda k: ",".join(x.decode("ascii") for x in m.get(k, []))
		return (self.name, self.version, where, self.n_bytes, "yes" if self.packed else "no", len(self.payload), features, self.root,
		        self.algo, hashlib.sha256(self.secret).hexdigest(), "yes" if m.get(16, [0])[0] or m.get(15, [0])[0] else "no",
		        "yes" if m.get(6, [0])[0] else "no", listing(7), listing(8), listing(9))
