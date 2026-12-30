/* SPDX-License-Identifier: GPL-2.0-or-later
 * Puts a new version of the phone's system in place (update.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifdef NX2P_DEV
#include "update.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nx2p_log.h"
#include "pack.h"

#define PHASE "UPDATE"
enum { SUPER = NX2_PACK_SUPER, PIECE = NX2_PACK_PIECE, AT_ONCE = 16 /* pieces in one write */, COPY = 1 << 20, PATH = 300 };
#define PART (1ULL << 30)       /* of the disk in one file */

struct update {
	char app[160], from[180];
	uint64_t disk;          /* bytes */
	unsigned packs, pieces, done, told;
	unsigned char super[2][SUPER];
	unsigned char *buffer;  /* AT_ONCE pieces */
	void (*say)(const char *fmt, ...);
};

static int whole(int fd, void *b, size_t n, int out)
{
	for (size_t done = 0; done < n;) {
		const ssize_t r = out ? write(fd, (char *)b + done, n - done) : read(fd, (char *)b + done, n - done);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		done += (size_t)r;
	}
	return 0;
}

static int problem(const char *what, const char *where)
{
	nx2p_log(NX2P_RUNTIME, NX2P_K, PHASE, "ERROR", "%s: %s (errno %d)", what, where, errno);
	return -1;
}

static int there(const char *path)
{
	struct stat st;
	return !stat(path, &st) && S_ISREG(st.st_mode);
}

/* ---- the system disk ---- */
static int parts_open(const struct update *u, const char *dir, int *fd, int n)
{
	for (int i = 0; i < n; i++) {
		char path[PATH];
		struct stat st;
		const uint64_t want = (uint64_t)i < u->disk / PART ? PART : u->disk % PART;
		nx2p_snprintf(path, sizeof(path), "%s/disk/root.%03d", dir, i);
		fd[i] = open(path, O_RDWR | O_CREAT, 0644);
		if (fd[i] < 0 || fstat(fd[i], &st) || ((uint64_t)st.st_size != want && ftruncate(fd[i], (off_t)want)))
			return problem("the disk does not get its size", path);
	}
	return 0;
}

static int flush(struct update *u, const int *fd, uint32_t first, unsigned n)
{
	const uint64_t at = (uint64_t)first * PIECE;
	const int part = (int)(at / PART);
	if (!n)
		return 0;
	if (at + (uint64_t)n * PIECE > u->disk || lseek(fd[part], (off_t)(at % PART), SEEK_SET) < 0 || whole(fd[part], u->buffer, (size_t)n * PIECE, 1))
		return problem("a piece of the disk is not written", "root");
	u->done += n;
	if (u->done * 4ULL / u->pieces > u->told) {
		u->told = (unsigned)(u->done * 4ULL / u->pieces);
		u->say("   %u %%", u->told * 25);
	}
	return 0;
}

static int root(struct update *u, const char *dir, const char *name)
{
	const int parts = (int)((u->disk + PART - 1) / PART);
	unsigned char super[SUPER];
	char path[PATH];
	int fd[8], rc = -1;
	if (parts < 1 || parts > 8)
		return problem("no such size", name);
	nx2p_snprintf(path, sizeof(path), "%s/disk/root.000", dir);
	const int now = open(path, O_RDONLY);
	const int known = now >= 0 && lseek(now, SUPER, SEEK_SET) == SUPER && !whole(now, super, SUPER, 0);
	if (now >= 0)
		close(now);
	if (known && !memcmp(super, u->super[1], SUPER))
		return 0;                               /* it was only the rest that was missing */
	if (!known || memcmp(super, u->super[0], SUPER)) {
		nx2p_log(NX2P_RUNTIME, NX2P_K, PHASE, "WARN", "%s has another system than the one this update is for", name);
		u->say("The update does not fit %s and is left out there.", name);
		return 1;
	}
	u->say("%s gets an update. Please do not switch off.", name);
	u->done = u->told = 0;
	for (int i = 0; i < 8; i++)
		fd[i] = -1;
	if (parts_open(u, dir, fd, parts))
		goto out;
	for (unsigned k = 0; k < u->packs; k++) {
		const char *why;
		uint32_t number = 0, first = 0;
		unsigned n = 0;
		int r = 0;
		nx2p_snprintf(path, sizeof(path), "%s/root-%02u.pak", u->from, k);
		struct nx2_pack *p = nx2_pack_open(path, u->super[1], &why);
		if (!p) {
			problem(why ? why : "it is missing", path);
			goto out;
		}
		while ((r = nx2_pack_next(p, &number)) > 0) {
			/* The one that makes it the new disk comes last, when everything else is on the card */
			const int last = !number;
			if (n && (n == AT_ONCE || number != first + n || !((uint64_t)number * PIECE % PART) || last)) {
				if (flush(u, fd, first, n))
					break;
				n = 0;
			}
			for (int i = 0; last && i < parts; i++)
				if (fsync(fd[i]))
					r = problem("the card does not keep it", path);
			if (r < 0 || nx2_pack_unpack(p, u->buffer + (size_t)n * PIECE)) {
				r = r < 0 ? r : problem("a piece is damaged", path);
				break;
			}
			first = n++ ? first : number;
		}
		if (!r)
			r = flush(u, fd, first, n);
		nx2_pack_close(p);
		if (r) {
			problem("this pack is not on the disk", path);
			goto out;
		}
	}
	for (int i = parts; i < 8; i++) {       /* the old one was longer */
		nx2p_snprintf(path, sizeof(path), "%s/disk/root.%03d", dir, i);
		(void)remove(path);
	}
	rc = 0;
out:
	for (int i = 0; i < parts; i++)
		if (fd[i] >= 0 && ((!rc && fsync(fd[i])) | close(fd[i])))
			rc = problem("the card does not keep it", "root");
	return rc;
}

/* ---- the packs beside it ---- */
struct recipe { char magic[8]; uint64_t size; uint32_t crc, count; };
struct step { uint32_t from, size; uint64_t at; };      /* from: 0 rest, 1 start.pak, 2 apps.pak, 16 and on: root-00.pak */

static int source(const struct update *u, const char *dir, uint32_t from)
{
	char path[PATH];
	if (from >= 16)
		nx2p_snprintf(path, sizeof(path), "%s/root-%02u.pak", u->from, from - 16);
	else if (from)
		nx2p_snprintf(path, sizeof(path), "%s/disk/%s", dir, from == 1 ? "start.pak" : "apps.pak");
	else
		nx2p_snprintf(path, sizeof(path), "%s/rest", u->from);
	return open(path, O_RDONLY);
}

/* <name>.new beside the old one, which may still be needed for the other one */
static int cook(struct update *u, const char *dir, const char *name)
{
	char path[PATH];
	struct recipe r = { 0 };
	struct step *s = NULL;
	int in[16 + 100], rc = -1;
	uint64_t made = 0;
	uint32_t crc = 0;
	for (size_t i = 0; i < sizeof(in) / sizeof(in[0]); i++)
		in[i] = -1;
	nx2p_snprintf(path, sizeof(path), "%s/%s.rez", u->from, name);
	const int f = open(path, O_RDONLY);
	if (f < 0 || whole(f, &r, sizeof(r), 0) || memcmp(r.magic, "NX2REZ01", 8) || !r.count || r.count > 1U << 20 ||
	    !(s = malloc(r.count * sizeof(*s))) || whole(f, s, r.count * sizeof(*s), 0)) {
		if (f >= 0)
			close(f);
		free(s);
		return problem("no recipe", path);
	}
	close(f);
	nx2p_snprintf(path, sizeof(path), "%s/disk/%s.new", dir, name);
	const int out = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (out < 0 || ftruncate(out, (off_t)r.size) || lseek(out, 0, SEEK_SET))
		goto out;
	size_t held = 0;                /* small steps, few writes */
	const size_t room = (size_t)AT_ONCE * PIECE;
	for (uint32_t i = 0; i < r.count; i++) {
		if (s[i].from >= sizeof(in) / sizeof(in[0]) || (in[s[i].from] < 0 && (in[s[i].from] = source(u, dir, s[i].from)) < 0) ||
		    lseek(in[s[i].from], (off_t)s[i].at, SEEK_SET) < 0)
			goto out;
		for (uint32_t done = 0; done < s[i].size;) {
			const size_t n = s[i].size - done < room - held ? s[i].size - done : room - held;
			if (whole(in[s[i].from], u->buffer + held, n, 0))
				goto out;
			held += n;
			done += (uint32_t)n;
			if (held == room || (i == r.count - 1 && done == s[i].size)) {
				crc = nx2_crc32(crc, u->buffer, held);
				if (whole(out, u->buffer, held, 1))
					goto out;
				made += held;
				held = 0;
			}
		}
	}
	rc = made == r.size && crc == r.crc && !fsync(out) ? 0 : -1;
out:
	for (size_t i = 0; i < sizeof(in) / sizeof(in[0]); i++)
		if (in[i] >= 0)
			close(in[i]);
	if (out >= 0)
		close(out);
	free(s);
	if (rc) {
		problem("this pack is not put together", path);
		remove(path);
	}
	return rc;
}

/* The card's file system does not rename over a file */
static int swap(const char *from, const char *to)
{
	return (remove(to) && errno != ENOENT) || rename(from, to) ? problem("not in its place", to) : 0;
}

static int copy(struct update *u, const char *from, const char *to)
{
	char part[PATH];
	nx2p_snprintf(part, sizeof(part), "%s.new", to);
	const int in = open(from, O_RDONLY), out = in < 0 ? -1 : open(part, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	ssize_t n = -1;
	while (out >= 0 && (n = read(in, u->buffer, COPY)) > 0)
		if (whole(out, u->buffer, (size_t)n, 1)) {
			n = -1;
			break;
		}
	int rc = n || fsync(out) ? -1 : 0;
	if (in >= 0)
		close(in);
	if (out >= 0 && close(out))
		rc = -1;
	return rc ? problem("not copied", to) : swap(part, to);
}

static void packs(struct update *u, const char *dir)
{
	static const char *const names[] = { "start.pak", "apps.pak" };
	char a[PATH], b[PATH];
	int ready = 0;
	for (int i = 0; i < 2; i++) {
		nx2p_snprintf(a, sizeof(a), "%s/%s.rez", u->from, names[i]);
		ready += there(a) && !cook(u, dir, names[i]);
	}
	/* Without them the start only takes longer: one that belongs to another disk is not used */
	for (int i = 0; i < 2; i++) {
		nx2p_snprintf(a, sizeof(a), "%s/disk/%s.new", dir, names[i]);
		nx2p_snprintf(b, sizeof(b), "%s/disk/%s", dir, names[i]);
		if (there(a))
			(void)swap(a, b);
	}
	nx2p_log(NX2P_RUNTIME, NX2P_K, PHASE, ready == 2 ? "INFO" : "WARN", "%d of 2 packs are new", ready);
}

static int edition(struct update *u, const char *dir, const char *name)
{
	char a[PATH], b[PATH];
	nx2p_snprintf(a, sizeof(a), "%s/%s.manifest", u->from, name);
	if (!there(a))
		return 0;
	int rc = root(u, dir, name);
	if (rc)
		return rc < 0 ? -1 : 0;
	packs(u, dir);
	nx2p_snprintf(a, sizeof(a), "%s/start.ani", u->from);
	nx2p_snprintf(b, sizeof(b), "%s/disk/start.ani", dir);
	if (there(a) && copy(u, a, b))
		return -1;
	nx2p_snprintf(a, sizeof(a), "%s/%s.manifest", u->from, name);
	nx2p_snprintf(b, sizeof(b), "%s/manifest.sha256", dir);
	if (copy(u, a, b))
		return -1;
	nx2p_log(NX2P_RUNTIME, NX2P_K, PHASE, "INFO", "%s has its new system", name);
	u->say("%s is up to date.", name);
	return 0;
}

int nx2p_update(const char *app, void (*say)(const char *fmt, ...))
{
	static const char *const files[] = { "super", "rest", "start.pak.rez", "apps.pak.rez", "start.ani", "NX2Phone-Dev.manifest",
		"NX2Phone.manifest", "id" };
	struct update *u = calloc(1, sizeof(*u));
	char path[PATH], line[80] = "", release[160];
	int rc = -1;
	if (!u)
		return -1;
	u->say = say;
	nx2p_snprintf(u->app, sizeof(u->app), "%s", app);
	nx2p_snprintf(u->from, sizeof(u->from), "%s/update", app);
	nx2p_snprintf(path, sizeof(path), "%s/ready", u->from);
	if (!there(path)) {
		free(u);
		return 0;
	}
	int f = open(path, O_RDONLY);
	const ssize_t n = f < 0 ? -1 : read(f, line, sizeof(line) - 1);
	if (f >= 0)
		close(f);
	nx2p_snprintf(path, sizeof(path), "%s/super", u->from);
	f = open(path, O_RDONLY);
	const int super = f >= 0 && !whole(f, u->super, sizeof(u->super), 0);
	if (f >= 0)
		close(f);
	if (n <= 0 || sscanf(line, "NX2UPDATE1 %" SCNu64 " %u %u", &u->disk, &u->packs, &u->pieces) != 3 || !super || u->disk % PIECE ||
	    !u->packs || u->packs > 99 || !u->pieces || !(u->buffer = aligned_alloc(4096, (size_t)AT_ONCE * PIECE))) {
		problem("this is no update", u->from);  /* nothing has been touched */
		rc = 0;
		goto out;
	}
	nx2p_log(NX2P_RUNTIME, NX2P_K, PHASE, "INFO", "%u pieces in %u packs for a disk of %llu MiB", u->pieces, u->packs,
		 (unsigned long long)(u->disk >> 20));
	const size_t l = strlen(app);
	const int beside = l > 4 && !strcmp(app + l - 4, "-Dev");
	nx2p_snprintf(release, sizeof(release), "%.*s", (int)(l - (beside ? 4 : 0)), app);
	if (edition(u, app, "NX2Phone-Dev") || (beside && edition(u, release, "NX2Phone"))) {
		say("The update is not finished yet. Please start once more.");
		goto out;
	}
	rc = 0;
	nx2p_snprintf(path, sizeof(path), "%s/ready", u->from);
	if (remove(path)) {
		problem("it stays", path);
		goto out;
	}
	for (unsigned i = 0; i < u->packs + sizeof(files) / sizeof(files[0]); i++) {
		if (i < u->packs)
			nx2p_snprintf(path, sizeof(path), "%s/root-%02u.pak", u->from, i);
		else
			nx2p_snprintf(path, sizeof(path), "%s/%s", u->from, files[i - u->packs]);
		(void)remove(path);
	}
	(void)rmdir(u->from);
out:
	free(u->buffer);
	free(u);
	return rc;
}
#endif
