/* SPDX-License-Identifier: GPL-2.0-or-later
 * SpiderMonkey 161.0.1, GNU build-id cdf9f746b1e0c09206e6be75ff475ab177a8baaa.
 * On Linux MapAlignedPages ignores Commit::No, and MarkPagesInUseHard
 * just checks alignment and returns true. Without demand paging that costs
 * 128 MiB per JS runtime. Restore the reserve/commit contract at those two
 * sites, before the loader scans for syscalls. Never guess from mmap size.
 * The grow calls include both semispaces, including growth beyond 64 MiB.
 * A failed reservation returns NULL, a failed grow returns false.
 */
#include <string.h>
#include "firefox.h"

#define MOV_W8(n) (0x52800008u | (((n) & 0xffffu) << 5))
#define MOVK_W8(n) (0x72a00008u | (((n) >> 16) << 5))
#define SVC 0xd4000001u
#define RET 0xd65f03c0u

int nx2_nursery_rewrite(uint8_t *image, uint64_t span, uint64_t fingerprint)
{
	/* Layout, section headers and ALL executable bytes, computed already
	 * by the plan cache. Check the original words on every load as well. */
	enum { RESERVE = 0x7c7a8ec, COMMIT = 0x7c40374 };
	static const uint32_t reserve[] = { 0x0a200103, 0x52a10000, 0x97ff1190, 0xb4000420, 0x52a10009 };
	static const uint32_t commit[] = { 0xf81f0ffe, 0x97ffffa2, 0x52800020, 0xf84107fe, RET };
	static const uint32_t r[] = { MOV_W8(NX2_SYS_NURSERY_RESERVE), MOVK_W8(NX2_SYS_NURSERY_RESERVE), SVC };
	static const uint32_t c[] = { MOV_W8(NX2_SYS_GC_COMMIT), MOVK_W8(NX2_SYS_GC_COMMIT), SVC, RET };
	if (fingerprint != UINT64_C(0xd91c96b3f05f88e9) || span < RESERVE + sizeof(reserve) ||
	    memcmp(image + RESERVE, reserve, sizeof(reserve)) || memcmp(image + COMMIT, commit, sizeof(commit)))
		return 0;
	memcpy(image + RESERVE, r, sizeof(r));
	memcpy(image + COMMIT, c, sizeof(c));
	return 1;
}

/* Firefox 161.0.1, build-id 50303f1b5edfb75a8d282812b18f244725ce22d6.
 * This executable overrides libc abort(). Its mozalloc_abort writes a
 * diagnostic, stores to address zero, then calls abort(), which in turn
 * calls mozalloc_abort. After nx2_quiet_crashes removes the store this
 * can recurse until the guest overflows its stack (consistent with S67/69).
 * Keep the original diagnostic and stop at abort() with SIGABRT. */
int nx2_firefox_abort_rewrite(uint8_t *image, uint64_t span, uint64_t fingerprint)
{
	enum { MOZALLOC = 0x485f8, END_MOZALLOC = 0x48634, ABORT = 0x4864c };
	static const uint32_t save_lr = 0xf81e0ffe; /* str x30,[sp,#-32]! */
	static const uint32_t tail[] = {
		0xaa1f03e8, 0xf945e129, 0xf9000133, 0x52800409, 0xf9000109, 0x94000001,
		0xf81f0ffe, 0xd503201f, 0x50e29120, 0x97ffffe8
	};
	static const uint32_t stop[] = { MOV_W8(NX2_SYS_MOZ_ABORT), MOVK_W8(NX2_SYS_MOZ_ABORT), SVC };
	if (fingerprint != UINT64_C(0x4dfadcd64a1076e8) || span < END_MOZALLOC + sizeof(tail) ||
	    memcmp(image + MOZALLOC, &save_lr, sizeof(save_lr)) ||
	    memcmp(image + END_MOZALLOC, tail, sizeof(tail)))
		return 0;
	/* The bl at 0x48648 overwrote the actual caller with the same address
	 * on every abort. Recover the caller in guest code and fall through
	 * into the non-returning abort veneer. No host read of the guest stack. */
	static const uint32_t caller[] = { 0xf94003fe, 0xd503201f, 0xd503201f }; /* ldr x30,[sp]; nop; nop */
	memcpy(image + ABORT - sizeof(caller), caller, sizeof(caller));
	memcpy(image + ABORT, stop, sizeof(stop));
	return 1;
}

static int words_equal(const uint8_t *image, uint64_t span, uint64_t at, const uint32_t *w, size_t n)
{
	return at + n * 4 <= span && !memcmp(image + at, w, n * 4);
}

static uint32_t bl_to(uint64_t from, uint64_t to)
{
	return 0x94000000u | ((uint32_t)((int64_t)(to - from) / 4) & 0x03ffffffu);
}

/* LibreWolf 162.0.1-1 (official linux-arm64 package, libxul.so SHA-256 b70b14c961d8a760...):
 * the same contiguous 128 MiB nursery as Firefox 161, compiled
 * differently. MarkPagesInUseHard is inlined, so its four nursery call
 * sites (Space::grow for both semispaces, at init and on resize) only call
 * CheckDecommit, an assertion-only alignment check. CheckDecommit becomes
 * "ret", and the four words after its entry hold the commit veneer the
 * nursery sites now call. All original words are checked before any write. */
int nx2_librewolf_nursery_rewrite(uint8_t *image, uint64_t span)
{
	enum { RESERVE = 0x52646c8, CHECK = 0x5263914, VENEER = CHECK + 4 };
	static const uint32_t reserve[] = { 0xd0032368, 0x52800029, 0x52a10000, 0x397bd108, 0x52a00201,
					    0x0a280122, 0x97fffd63, 0xb4000900, 0x52a10009, 0xf9406e74 };
	static const uint32_t check[] = { 0xf81f0ffe, 0xb4000180, 0xb4000281, 0xd00323c8, 0xf940cd08,
					  0x9ac80809, 0x9b088129, 0xb5000309 };
	static const struct { uint64_t at; uint32_t ctx[6]; unsigned n; } sites[] = {
		{ 0x5264718, { 0xb40005b4, 0xaa1403e1, 0x97fffc7d }, 3 },
		{ 0x52647dc, { 0xb4ffffd4, 0xf9404260, 0xaa1403e1, 0x97fffc4b }, 4 },
		{ 0x48ce424, { 0xeb1603a1, 0x54000080, 0xf9401268, 0x8b160100, 0x94265538 }, 5 },
		{ 0x48cf840, { 0xf9406e68, 0xeb0803a1, 0x54000800, 0xf9404269, 0x8b080120, 0x94265030 }, 6 },
	};
	if (!words_equal(image, span, RESERVE, reserve, 10) || !words_equal(image, span, CHECK, check, 8))
		return 0;
	for (size_t i = 0; i < sizeof(sites) / sizeof(sites[0]); i++) {
		uint64_t bl = sites[i].at + 4 * (sites[i].n - 1);
		if (!words_equal(image, span, sites[i].at, sites[i].ctx, sites[i].n) ||
		    sites[i].ctx[sites[i].n - 1] != bl_to(bl, CHECK))
			return 0;
	}
	/* reserve: mov w1 / bic w2 / bl MapAlignedPages -> nursery reservation */
	static const uint32_t r[] = { MOV_W8(NX2_SYS_NURSERY_RESERVE), MOVK_W8(NX2_SYS_NURSERY_RESERVE), SVC };
	memcpy(image + RESERVE + 16, r, sizeof(r));
	static const uint32_t v[] = { RET, MOV_W8(NX2_SYS_GC_COMMIT), MOVK_W8(NX2_SYS_GC_COMMIT), SVC, RET };
	memcpy(image + CHECK, v, sizeof(v));
	for (size_t i = 0; i < sizeof(sites) / sizeof(sites[0]); i++) {
		uint64_t bl = sites[i].at + 4 * (sites[i].n - 1);
		uint32_t to = bl_to(bl, VENEER);
		memcpy(image + bl, &to, 4);
	}
	return 1;
}

static uint64_t bl_target(const uint32_t *w, uint64_t at)     /* in words; UINT64_MAX: no call */
{
	if (w[at] >> 26 != 0x25)
		return UINT64_MAX;
	const int32_t by = (int32_t)(w[at] << 6) >> 6;
	return (int64_t)at + by < 0 ? UINT64_MAX : at + (uint64_t)(int64_t)by;
}

/* Fennec from F-Droid, and whatever else has Gecko in it, comes anew every
 * month: no addresses, but what the code looks like. Nursery::init asks for
 * the 128 MiB (alignment 1 MiB, commit only if it could not be done later) and
 * commits the first piece with the next call. Without this each JavaScript
 * runtime took 128 MiB in one piece, a browser two of them, and on the
 * console Fennec ended with "out of memory" while 900 MiB were free. */
int nx2_gecko_nursery_rewrite(uint8_t *image, uint64_t span)
{
	enum { ALIGN = 0x52a00201 /* mov w1, #0x100000 */, BIC = 0x0a200103 /* bic w3, w8, w0 */,
	       SIZE = 0x52a10000 /* mov w0, #0x8000000 */, AGAIN = 0x52a10009 /* mov w9, #0x8000000 */ };
	uint32_t *w = (uint32_t *)(void *)image;
	const uint64_t n = span / 4;
	for (uint64_t i = 4; i + 48 < n; i++) {
		if (__builtin_expect(w[i] != BIC, 1) || w[i + 1] != SIZE || w[i + 2] >> 26 != 0x25 /* bl */ ||
		    (w[i + 3] & 0xff00001fu) != 0xb4000000u /* cbz x0 */ || w[i + 4] != AGAIN ||
		    (w[i - 1] != ALIGN && w[i - 2] != ALIGN && w[i - 3] != ALIGN))
			continue;
		uint64_t at = i + 5, to = UINT64_MAX;
		while (at < i + 40 && (to = bl_target(w, at)) == UINT64_MAX)
			at++;
		/* MarkPagesInUseHard: str x30; bl CheckDecommit; mov w0, #1; ldr x30; ret */
		if (at == i + 40 || to + 5 > n || w[to] != 0xf81f0ffe || w[to + 1] >> 26 != 0x25 ||
		    w[to + 2] != 0x52800020 || w[to + 3] != 0xf84107fe || w[to + 4] != RET)
			continue;
		static const uint32_t r[] = { MOV_W8(NX2_SYS_NURSERY_RESERVE), MOVK_W8(NX2_SYS_NURSERY_RESERVE), SVC };
		static const uint32_t c[] = { MOV_W8(NX2_SYS_GC_COMMIT), MOVK_W8(NX2_SYS_GC_COMMIT), SVC, RET };
		memcpy(w + i, r, sizeof(r));
		memcpy(w + to, c, sizeof(c));
		return 1;
	}
	return 0;
}

/* LibreWolf 162.0.1-1 executable: abort() and mozalloc_abort() call each
 * other as in Firefox 161, but they are not adjacent. Keep the diagnostic
 * store, recover the caller of mozalloc_abort and stop with SIGABRT; direct
 * abort() callers stop at abort's entry. */
int nx2_librewolf_abort_rewrite(uint8_t *image, uint64_t span)
{
	enum { MOZALLOC = 0xc4630, TAIL = MOZALLOC + 0x30, ABORT = 0x32f90 };
	static const uint32_t moz[] = { 0xf81e0ffe, 0xa9014ff4, 0xd0000214, 0xaa0003f3, 0xf9439694, 0xf9400281,
					0x9400c1c2, 0xf9400281, 0x52800140, 0x9400c20f, 0xb00002a9, 0x9102a129,
					0xaa1f03e8, 0xf9000133, 0x52800409, 0xf9000109, 0x97fdba48 };
	static const uint32_t ab[] = { 0xf81f0ffe, 0xb0fffee0, 0x913fb400, 0x940245a5 };
	if (!words_equal(image, span, MOZALLOC, moz, 17) || !words_equal(image, span, ABORT, ab, 4) ||
	    moz[16] != bl_to(TAIL + 16, ABORT) || ab[3] != bl_to(ABORT + 12, MOZALLOC))
		return 0;
	static const uint32_t tail[] = { 0xf9000133 /* str x19,[x9] */, 0xf94003fe /* ldr x30,[sp] */,
					 MOV_W8(NX2_SYS_MOZ_ABORT), MOVK_W8(NX2_SYS_MOZ_ABORT), SVC };
	static const uint32_t stop[] = { MOV_W8(NX2_SYS_MOZ_ABORT), MOVK_W8(NX2_SYS_MOZ_ABORT), SVC };
	memcpy(image + TAIL, tail, sizeof(tail));
	memcpy(image + ABORT, stop, sizeof(stop));
	return 1;
}

/* GeckoView's libmozglue.so overrides libc abort() to call mozalloc_abort(),
 * while mozalloc_abort() logs the message, stores to address 0 and calls
 * abort(). Once nx2_quiet_crashes removes the null store, those two recurse
 * until the guest overflows its stack and kills the host. Find mozalloc_abort
 * in .dynsym (only when libmozglue also defines abort) and turn its final
 * mov/str-to-zero/bl-abort tail into NX2_SYS_MOZ_ABORT. */
int nx2_mozglue_abort_rewrite(uint8_t *image, uint64_t span, const Elf64_Shdr *sh, int shnum)
{
	if (!sh || shnum <= 0)
		return 0;
	const Elf64_Shdr *ds = NULL, *st = NULL;
	for (int i = 0; i < shnum; i++) {
		if (sh[i].sh_type == SHT_DYNSYM && sh[i].sh_entsize == sizeof(Elf64_Sym) &&
		    sh[i].sh_link < (unsigned)shnum && sh[sh[i].sh_link].sh_type == SHT_STRTAB) {
			ds = &sh[i];
			st = &sh[sh[i].sh_link];
			break;
		}
	}
	if (!ds || ds->sh_addr > span || ds->sh_size > span - ds->sh_addr ||
	    st->sh_addr > span || st->sh_size > span - st->sh_addr)
		return 0;
	const size_t nsym = (size_t)(ds->sh_size / sizeof(Elf64_Sym));
	const char *str = (const char *)(image + st->sh_addr);
	uint64_t moz_addr = 0, moz_size = 0;
	int has_abort = 0;
	for (size_t i = 0; i < nsym; i++) {
		Elf64_Sym sym;
		memcpy(&sym, image + ds->sh_addr + i * sizeof(sym), sizeof(sym));
		if (sym.st_shndx == SHN_UNDEF || ELF64_ST_TYPE(sym.st_info) != STT_FUNC ||
		    sym.st_name >= st->sh_size)
			continue;
		const char *name = str + sym.st_name;
		size_t maxn = (size_t)(st->sh_size - sym.st_name);
		if (strnlen(name, maxn) == maxn)
			continue;
		if (!strcmp(name, "mozalloc_abort")) {
			moz_addr = sym.st_value;
			moz_size = sym.st_size;
		} else if (!strcmp(name, "abort")) {
			has_abort = 1;
		}
	}
	if (!has_abort || moz_size < 16 || moz_size > 512 || (moz_addr & 3) || (moz_size & 3) ||
	    moz_addr > span || moz_size > span - moz_addr)
		return 0;
	const uint64_t tail = moz_addr + moz_size - 12;
	uint32_t w[3];
	memcpy(w, image + tail, sizeof(w));
	if ((w[0] & 0x7f800000u) != 0x52800000u ||   /* mov wR/xR, #imm */
	    (w[1] & 0xbffffc00u) != 0xb9000000u ||   /* str wT/xT, [xN] */
	    (w[2] & 0xfc000000u) != 0x94000000u)     /* bl abort@plt */
		return 0;
	static const uint32_t stop[] = { MOV_W8(NX2_SYS_MOZ_ABORT), MOVK_W8(NX2_SYS_MOZ_ABORT), SVC };
	memcpy(image + tail, stop, sizeof(stop));
	return 1;
}

/* Default preferences for Gecko-based mobile browsers (Fennec, IronFox, etc.).
 * Enforces W^X / interpreter JS, keeps WebRender in-process (avoids a separate
 * 500 MiB GPU process whose cross-process SurfaceView stays blank), and keeps
 * content/worker counts within the console's memory and thread budget.
 * Parsed as PrefValueKind::Default so user about:config still overrides. */
const char nx2_gecko_default_prefs[] =
	"pref(\"javascript.options.content_process_write_protect_code\", true);\n"
	"pref(\"javascript.options.main_process_disable_jit\", true);\n"
	"pref(\"javascript.options.other_processes_disable_jit\", true);\n"
	"pref(\"javascript.options.baselinejit\", false);\n"
	"pref(\"javascript.options.ion\", false);\n"
	"pref(\"javascript.options.native_regexp\", false);\n"
	"pref(\"javascript.options.wasm_baselinejit\", false);\n"
	"pref(\"javascript.options.wasm_optimizingjit\", false);\n"
	"pref(\"dom.ipc.processCount\", 1);\n"
	"pref(\"dom.ipc.processCount.web\", 1);\n"
	"pref(\"dom.ipc.processCount.webIsolated\", 1);\n"
	"pref(\"dom.ipc.processCount.file\", 1);\n"
	"pref(\"dom.ipc.processCount.extension\", 1);\n"
	"pref(\"dom.ipc.processCount.privilegedabout\", 1);\n"
	"pref(\"dom.ipc.processCount.privilegedmozilla\", 1);\n"
	"pref(\"dom.ipc.keepProcessesAlive.web\", 0);\n"
	"pref(\"dom.ipc.keepProcessesAlive.extension\", 0);\n"
	"pref(\"dom.ipc.processPrelaunch.enabled\", false);\n"
	"pref(\"dom.ipc.processHangMonitor\", false);\n"
	"pref(\"dom.ipc.reportProcessHangs\", false);\n"
	"pref(\"fission.autostart\", false);\n"
	"pref(\"fission.webContentIsolationStrategy\", 0);\n"
	"pref(\"browser.tabs.remote.separatePrivilegedContentProcess\", false);\n"
	"pref(\"browser.tabs.remote.separatePrivilegedMozillaWebContentProcess\", false);\n"
	"pref(\"browser.tabs.remote.separateFileUriProcess\", false);\n"
	"pref(\"extensions.webextensions.remote\", false);\n"
	"pref(\"layers.gpu-process.enabled\", false);\n"
	"pref(\"layers.gpu-process.force-enabled\", false);\n"
	"pref(\"media.rdd-process.enabled\", false);\n"
	"pref(\"media.utility-process.enabled\", false);\n"
	"pref(\"network.process.enabled\", false);\n"
	"pref(\"security.sandbox.content.level\", 0);\n"
	"pref(\"gfx.webrender.multithreading\", false);\n"
	"pref(\"gfx.webrender.render-backend-thread-count\", 1);\n"
	"pref(\"gfx.webrender.enable-low-priority-pool\", false);\n"
	"pref(\"layout.css.stylo-threads\", 1);\n"
	"pref(\"javascript.options.mem.gc_max_parallel_marking_threads\", 1);\n"
	"pref(\"javascript.options.mem.gc_max_helper_threads\", 1);\n"
	"pref(\"javascript.options.mem.nursery.max_kb\", 16384);\n"
	"pref(\"image.decode-threads\", 1);\n"
	/* VP9 and AV1 are decoded by the browser itself: Android's decoders do it in software as well here, and for
	 * them it starts a program of its own with 250 MiB. What it cannot decode (H.264) still goes there. */
	"pref(\"media.android-media-codec.preferred\", false);\n"
	/* without a chip that decodes VP9 it would not tell a page that it can, and video sites then send H.264 */
	"pref(\"media.mediasource.vp9.enabled\", true);\n"
	"pref(\"media.mediasource.eviction_threshold.video\", 41943040);\n"
	"pref(\"media.mediasource.eviction_threshold.audio\", 5242880);\n"
	"pref(\"media.eme.enabled\", false);\n"
	"pref(\"media.gmp-provider.enabled\", false);\n"
	"pref(\"media.gmp-widevinecdm.enabled\", false);\n"
	"pref(\"media.gmp-gmpopenh264.enabled\", false);\n"
	"pref(\"network.http.http3.enable\", false);\n"
	"pref(\"browser.tabs.unloadOnLowMemory\", true);\n"
	"pref(\"browser.sessionhistory.max_total_viewers\", 0);\n"
	"pref(\"browser.cache.memory.capacity\", 32768);\n"
	"pref(\"image.mem.surfacecache.max_size_kb\", 65536);\n";

/* GeckoRuntime overwrites MOZ_DEFAULT_PREFS via GeckoLoader.putenv(), which
 * calls strdup(x0) then putenv(x0). Replace `mov xR, x0; bl strdup@plt` inside
 * Java_org_mozilla_gecko_mozglue_GeckoLoader_putenv with a 2-word runtime call
 * that copies x0 (appending nx2_gecko_default_prefs when x0 starts with
 * "MOZ_DEFAULT_PREFS=") and preserves xR for ReleaseStringUTFChars. */
int nx2_mozglue_putenv_rewrite(uint8_t *image, uint64_t span, const Elf64_Shdr *sh, int shnum)
{
	if (!sh || shnum <= 0)
		return 0;
	const Elf64_Shdr *ds = NULL, *st = NULL;
	for (int i = 0; i < shnum; i++) {
		if (sh[i].sh_type == SHT_DYNSYM && sh[i].sh_entsize == sizeof(Elf64_Sym) &&
		    sh[i].sh_link < (unsigned)shnum && sh[sh[i].sh_link].sh_type == SHT_STRTAB) {
			ds = &sh[i];
			st = &sh[sh[i].sh_link];
			break;
		}
	}
	if (!ds || ds->sh_addr > span || ds->sh_size > span - ds->sh_addr ||
	    st->sh_addr > span || st->sh_size > span - st->sh_addr)
		return 0;
	const size_t nsym = (size_t)(ds->sh_size / sizeof(Elf64_Sym));
	const char *str = (const char *)(image + st->sh_addr);
	uint64_t fn_addr = 0, fn_size = 0;
	for (size_t i = 0; i < nsym; i++) {
		Elf64_Sym sym;
		memcpy(&sym, image + ds->sh_addr + i * sizeof(sym), sizeof(sym));
		if (sym.st_shndx == SHN_UNDEF || ELF64_ST_TYPE(sym.st_info) != STT_FUNC ||
		    sym.st_name >= st->sh_size)
			continue;
		const char *name = str + sym.st_name;
		size_t maxn = (size_t)(st->sh_size - sym.st_name);
		if (strnlen(name, maxn) < maxn &&
		    !strcmp(name, "Java_org_mozilla_gecko_mozglue_GeckoLoader_putenv")) {
			fn_addr = sym.st_value;
			fn_size = sym.st_size;
			break;
		}
	}
	if (fn_size < 32 || fn_size > 256 || (fn_addr & 3) || (fn_size & 3) ||
	    fn_addr > span || fn_size > span - fn_addr)
		return 0;
	for (uint64_t off = fn_addr + 4; off + 12 <= fn_addr + fn_size; off += 4) {
		uint32_t w[4];
		memcpy(w, image + off - 4, sizeof(w));
		uint32_t rd = w[1] & 31u;
		if ((w[0] & 0xff00001fu) == 0xb4000000u &&   /* cbz x0, ... */
		    (w[1] & 0xffffffe0u) == 0xaa0003e0u &&   /* mov xR, x0 */
		    rd >= 19u && rd <= 28u &&
		    (w[2] & 0xfc000000u) == 0x94000000u &&   /* bl strdup@plt */
		    (w[3] & 0xfc000000u) == 0x94000000u) {   /* bl putenv@plt */
			const uint32_t patch[2] = { MOV_W8(0x4e40u + rd), SVC };
			memcpy(image + off, patch, sizeof(patch));
			return 1;
		}
	}
	return 0;
}
