/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone - Project maintainer: EreCore (Dean Schroeder)
 *
 * The user's own apps. Next to the program is a folder "apps"; an APK in it, or
 * a folder with the parts of one (as the big games come), is given to the phone
 * once, after its start page came. What became of it is in apps/RESULT.txt.
 *
 * The phone sees nothing of the card. So each file comes through a pipe with a
 * name, straight from the card into the installer, and nothing lies around
 * twice: a game can have a gigabyte. The other end is os/init/phone/
 * system_ext/bin/nx2-apps.sh. What was installed the phone remembers itself, in
 * /data: with new data for the phone everything in the folder comes again.
 */
#include "stage.h"
#include "apps.h"
#include "rt.h"
#include "zip_stream.h"
#include "nx2kernel.h"
#include "nx2host.h"
#include <lkl.h>
#include <lkl_host.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define PH(x) NX2P_STAGE "." x
#define ROOM "/data/nx2apps"         /* list, pipes and answers, new with every start */
#define KNOWN "/data/nx2apps.txt"    /* successful split installs and old receipts */
#define PIECE (256 * 1024)
enum { APPS = 64, PARTS = 48 };

struct app {
	const char *folder;
	uint64_t stamp;
	char name[160];              /* of the file or the folder */
	int parts;                   /* 0: one APK file; >0: folder or ZIP bundle parts */
	int from_zip;                /* 1: .xapk/.apks/.apkm streamed directly from ZIP */
	unsigned long long size;     /* sum of APK bytes (passed to pm install-create -S) */
	char part[PARTS][192];
	unsigned long long part_size[PARTS];
	struct nx2_zip_entry zpart[PARTS];
};
static struct app *apps;
static int count;
static _Atomic int stopping;
static nx2h_thread_t thread;
static int running;
static char folders[2][512];
static void tell(const struct app *a, const char *text, const char *answer);

static int is_apk(const char *n)
{
	const size_t l = strlen(n);
	return l > 4 && !strcasecmp(n + l - 4, ".apk") && n[0] != '.';
}

static int is_bundle(const char *n)
{
	const size_t l = strlen(n);
	return l > 5 && n[0] != '.' &&
	       (!strcasecmp(n + l - 5, ".xapk") || !strcasecmp(n + l - 5, ".apks") || !strcasecmp(n + l - 5, ".apkm"));
}

/* Skip non-arm64 ABI splits in multi-ABI bundles/folders so PackageManager does not reject the install. */
static int is_foreign_abi_split(const char *n)
{
	return (strstr(n, "armeabi") != NULL || strstr(n, "x86") != NULL || strstr(n, "mips") != NULL) &&
	       strstr(n, "arm64") == NULL;
}

/* The installer's side runs as Android's "shell", like everything that comes from a PC: whom the
 * system knows by name may also show a message. */
static void give(const char *path) { lkl_sys_fchownat(LKL_AT_FDCWD, path, 2000, 2000, 0); }

/* The phone's own files, through its kernel. */
static long put(const char *path, const char *text, int flags)
{
	const long fd = lkl_sys_open(path, LKL_O_WRONLY | LKL_O_CREAT | flags, 0600);
	if (fd < 0)
		return fd;
	const long n = lkl_sys_write((unsigned)fd, text, strlen(text));
	lkl_sys_close((unsigned)fd);
	return n == (long)strlen(text) ? 0 : n < 0 ? n : -LKL_EIO;
}

static char *get(const char *path)
{
	const long fd = lkl_sys_open(path, LKL_O_RDONLY, 0);
	char *text = fd < 0 ? NULL : calloc(1, 65536);
	size_t n = 0;
	for (long r; text && n < 65535 && (r = lkl_sys_read((unsigned)fd, text + n, 65535 - n)) > 0; n += (size_t)r)
		;
	if (fd >= 0)
		lkl_sys_close((unsigned)fd);
	return text;
}

/* A cheap change detector, never a signature check. Android validates the
 * entire APK. Include data from both the front and the ZIP directory end
 * so replacing a file with another of the same size is visible. */
static int stamp(int fd, uint64_t size, int guest, uint64_t *out)
{
	unsigned char b[8192];
	uint64_t v = 14695981039346656037ULL;
	for (int part = 0; part < 2; ++part) {
		uint64_t off = part && size > sizeof(b) ? size - sizeof(b) : 0;
		if (part && !off)
			break;
		size_t len = size < sizeof(b) ? (size_t)size : sizeof(b);
		/* Each host file has a private descriptor. The console libc has
		 * no pread, and a short SD read may still leave data available. */
		if (!guest && lseek(fd, (off_t)off, SEEK_SET) != (off_t)off)
			return -1;
		for (size_t got = 0; got < len;) {
			long n = guest ? lkl_sys_pread64(fd, (char *)b + got, len - got, off + got) :
					 read(fd, b + got, len - got);
			if (n < 0 && (guest ? n == -LKL_EINTR : errno == EINTR))
				continue;
			if (n <= 0)
				return -1;
			got += (size_t)n;
		}
		for (size_t i = 0; i < len; ++i)
			v = (v ^ b[i]) * 1099511628211ULL;
	}
	*out = v ^ size;
	return 0;
}

static int read_stamp(const char *path, uint64_t size, uint64_t *out)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	int rc = stamp(fd, size, 0, out);
	close(fd);
	return rc;
}

/* Receipts from older builds include failed installs. For a single APK
 * check the actual installed base as well. This also handles uninstalls
 * and APKs already present on a phone image made on the PC. */
static int installed(int dir, int depth, const struct app *a)
{
	uint64_t buf[256];
	long n;
	while ((n = lkl_sys_getdents64(dir, (void *)buf, sizeof(buf))) > 0) {
		for (long at = 0; at < n;) {
			struct lkl_linux_dirent64 *d = (void *)((char *)buf + at);
			at += d->d_reclen;
			if (d->d_name[0] == '.' || (depth == 0 && strncmp(d->d_name, "~~", 2)))
				continue;
			int fd = lkl_sys_openat(dir, d->d_name, LKL_O_DIRECTORY | LKL_O_NOFOLLOW | LKL_O_RDONLY, 0);
			if (fd < 0)
				continue;
			int match = 0;
			if (!depth) {
				match = installed(fd, 1, a);
			} else {
				int base = lkl_sys_openat(fd, "base.apk", LKL_O_RDONLY | LKL_O_NOFOLLOW, 0);
				if (base >= 0) {
					struct lkl_stat st;
					uint64_t tag;
					match = !lkl_sys_fstat(base, &st) && (uint64_t)st.st_size == a->size &&
						!stamp(base, a->size, 1, &tag) && tag == a->stamp;
					lkl_sys_close(base);
				}
			}
			lkl_sys_close(fd);
			if (match)
				return 1;
		}
	}
	return 0;
}

static void key(const struct app *a, char *out, size_t n)
{
	nx2p_snprintf(out, n, "v2 %llu %llx\t%s\n", a->size, (unsigned long long)a->stamp, a->name);
}

static int known(const char *all, const struct app *a)
{
	if (!a->parts) {
		int dir = lkl_sys_open("/data/app", LKL_O_RDONLY | LKL_O_DIRECTORY, 0);
		if (dir < 0)
			return 0;
		int found = installed(dir, 0, a);
		lkl_sys_close(dir);
		return found;
	}
	char k[240];
	key(a, k, sizeof(k));
	for (const char *p = all; p && (p = strstr(p, k)); p++)
		if (p == all || p[-1] == '\n')
			return 1;
	return 0;
}

static int look(struct app *a, const char *folder, const char *name)
{
	char path[800];
	struct stat st;
	nx2p_snprintf(path, sizeof(path), "%s/%s", folder, name);
	if (strlen(name) >= sizeof(a->name) || strpbrk(name, "\r\t\n") || stat(path, &st))
		return 0;
	memset(a, 0, sizeof(*a));
	a->folder = folder;
	nx2p_snprintf(a->name, sizeof(a->name), "%s", name);
	if (!S_ISDIR(st.st_mode)) {
		unsigned long long fsz = (unsigned long long)st.st_size;
		if (!is_apk(name) && !is_bundle(name))
			return 0;
		if (!S_ISREG(st.st_mode) || !fsz || read_stamp(path, fsz, &a->stamp)) {
			tell(a, "APK is empty or cannot be read", "");
			return 0;
		}
		if (!is_bundle(name)) {
			a->size = fsz;
			return 1;
		}
		/* Direct .xapk/.apks/.apkm bundle: scan ZIP entries on host and stream over FIFOs. */
		int zfd = open(path, O_RDONLY);
		if (zfd < 0) {
			tell(a, "the archive cannot be read", "");
			return 0;
		}
		struct nx2_zip_entry *ents = calloc(128, sizeof(*ents));
		int nent = ents ? nx2_zip_scan(zfd, fsz, ents, 128) : -1;
		close(zfd);
		if (nent <= 0) {
			free(ents);
			tell(a, "the archive is damaged or not valid", "");
			return 0;
		}
		a->from_zip = 1;
		int apks = 0;
		for (int pass_idx = 0; pass_idx < 2; pass_idx++) {
			for (int k = 0; k < nent && a->parts < PARTS; k++) {
				const struct nx2_zip_entry *ze = &ents[k];
				size_t nl = strlen(ze->name);
				if (!nl || ze->name[nl - 1] == '/' || !ze->uncomp_size)
					continue;
				if (ze->method != 0 && ze->method != 8)
					continue;
				if (strpbrk(ze->name, "\r\t\n"))
					continue;
				const char *bn = strrchr(ze->name, '/');
				bn = bn ? bn + 1 : ze->name;
				if (pass_idx == 0) {
					if (!is_apk(bn) || is_foreign_abi_split(bn))
						continue;
					nx2p_snprintf(a->part[a->parts], sizeof(a->part[0]), "part_%d.apk", apks);
					a->part_size[a->parts] = (unsigned long long)ze->uncomp_size;
					a->zpart[a->parts] = *ze;
					a->size += (unsigned long long)ze->uncomp_size;
					a->parts++;
					apks++;
				} else {
					if (strncasecmp(ze->name, "Android/obb/", 12) != 0)
						continue;
					const char *rel = ze->name + 12;
					if (!*rel || strstr(rel, "..") || strlen(rel) + 5 >= sizeof(a->part[0]))
						continue;
					nx2p_snprintf(a->part[a->parts], sizeof(a->part[0]), "OBB:%s", rel);
					a->part_size[a->parts] = (unsigned long long)ze->uncomp_size;
					a->zpart[a->parts] = *ze;
					a->parts++;
				}
			}
		}
		free(ents);
		if (!apks) {
			tell(a, "contains no APK for arm64", "");
			return 0;
		}
		return 1;
	}
	DIR *d = opendir(path);
	for (struct dirent *e; d && (e = readdir(d));) {
		char part[960];
		if (!is_apk(e->d_name) || is_foreign_abi_split(e->d_name))
			continue;
		nx2p_snprintf(part, sizeof(part), "%s/%s", path, e->d_name);
		uint64_t tag;
		if (a->parts == PARTS || strlen(e->d_name) >= sizeof(a->part[0]) || strpbrk(e->d_name, "\r\t\n") ||
		    stat(part, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || read_stamp(part, st.st_size, &tag)) {
			tell(a, "parts of the APK are missing, cannot be read, or are too many", "");
			closedir(d);
			return 0;
		}
		/* Directory iteration order is not stable across cards. */
		for (const unsigned char *c = (const unsigned char *)e->d_name; *c; ++c)
			tag = (tag ^ *c) * 1099511628211ULL;
		a->stamp ^= tag;
		nx2p_snprintf(a->part[a->parts], sizeof(a->part[0]), "%s", e->d_name);
		a->part_size[a->parts++] = (unsigned long long)st.st_size;
		a->size += (unsigned long long)st.st_size;
	}
	if (d)
		closedir(d);
	return a->parts > 0;
}

/* A split install can be rejected before the next FIFO has a reader.
 * Check the response while waiting, too, or all subsequent apps stall. */
static int answer(int i, char *line, size_t size)
{
	char nr[16];
	const size_t l = (size_t)nx2p_snprintf(nr, sizeof(nr), "%d\t", i);
	char *all = get(ROOM "/result"), *p = all;
	while (p && strncmp(p, nr, l))
		p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL;
	if (p && strchr(p, '\n'))
		nx2p_snprintf(line, size, "%.*s", (int)strcspn(p + l, "\n"), p + l);
	free(all);
	return !!line[0];
}

struct fifo_sink_ctx {
	long to;
	uint64_t last;
	const char *bad;
};

static int fifo_sink(void *arg, const uint8_t *buf, size_t n)
{
	struct fifo_sink_ctx *sc = arg;
	for (size_t done = 0; !sc->bad && !stopping && done < n;) {
		const long w = lkl_sys_write((unsigned)sc->to, (const char *)buf + done, n - done);
		if (w > 0) {
			done += (size_t)w;
			sc->last = nx2h_monotonic_ns();
		} else if (w == -LKL_EAGAIN || w == -LKL_EINTR) {
			if (nx2h_monotonic_ns() - sc->last > 60000000000ULL)
				sc->bad = "the transfer was stopped";
			else
				nx2h_sleep_ns(500000);
		} else {
			sc->bad = "";
		}
	}
	return (sc->bad || stopping) ? -1 : 0;
}

static const char *pass_zip(int i, const char *zip_path, const struct nx2_zip_entry *e,
			    const char *pipe, char *line, size_t size)
{
	long to = -1;
	for (int wait = 0; !stopping && wait < 6000; wait++) {
		to = lkl_sys_open(pipe, LKL_O_WRONLY | LKL_O_NONBLOCK, 0);
		if (to != -LKL_ENXIO)
			break;
		if (wait % 5 == 0 && answer(i, line, size))
			return "";
		nx2h_sleep_ns(100000000);
	}
	if (to < 0)
		return "nobody in the phone takes it";
	const int fd = open(zip_path, O_RDONLY);
	struct fifo_sink_ctx sc = { .to = to, .last = nx2h_monotonic_ns(), .bad = NULL };
	if (fd < 0) {
		sc.bad = "the archive cannot be read";
	} else if (nx2_zip_stream(fd, e, fifo_sink, &sc) && !sc.bad && !stopping) {
		sc.bad = "the archive is damaged or cannot be read";
	}
	lkl_sys_close((unsigned)to);
	if (fd >= 0)
		close(fd);
	return sc.bad;
}

/* Even a source file removed since scanning must deliver EOF to its reader.
 * Keep writes nonblocking so shutdown never has to drain a stalled FIFO. */
static const char *pass(int i, const char *from, const char *pipe, char *line, size_t size)
{
	long to = -1;
	for (int wait = 0; !stopping && wait < 6000; wait++) {
		to = lkl_sys_open(pipe, LKL_O_WRONLY | LKL_O_NONBLOCK, 0);
		if (to != -LKL_ENXIO)
			break;
		if (wait % 5 == 0 && answer(i, line, size))
			return "";
		nx2h_sleep_ns(100000000);
	}
	if (to < 0)
		return "nobody in the phone takes it";
	const int fd = open(from, O_RDONLY);
	char *buf = malloc(PIECE);
	const char *bad = fd < 0 ? "the file cannot be read" : buf ? NULL : "not enough memory";
	uint64_t last = nx2h_monotonic_ns();
	for (ssize_t n; !bad && !stopping && (n = read(fd, buf, PIECE)) != 0;) {
		if (n < 0) {
			if (errno == EINTR)
				continue;
			bad = "the file cannot be read";
		}
		for (ssize_t done = 0; !bad && !stopping && done < n;) {
			const long w = lkl_sys_write((unsigned)to, buf + done, (size_t)(n - done));
			if (w > 0) {
				done += w;
				last = nx2h_monotonic_ns();
			} else if (w == -LKL_EAGAIN || w == -LKL_EINTR) {
				if (nx2h_monotonic_ns() - last > 60000000000ULL)
					bad = "the transfer was stopped";
				else
					nx2h_sleep_ns(500000);
			} else
				bad = "";
		}
	}
	lkl_sys_close((unsigned)to);
	if (fd >= 0)
		close(fd);
	free(buf);
	return bad;
}

/* What the installer says, in words that help. */
static const char *meaning(const char *answer)
{
	static const struct { const char *code, *text; } known_codes[] = {
		{ "NO_MATCHING_ABIS", "has no 64-bit code (arm64-v8a), and only that runs here" },
		{ "MISSING_SPLIT", "consists of several parts: put all of its APKs into a folder of their own in apps" },
		{ "INSUFFICIENT_STORAGE", "there is too little space on the memory card" },
		{ "UPDATE_INCOMPATIBLE", "is there already, but signed by somebody else: uninstall the old app first" },
		{ "VERSION_DOWNGRADE", "is older than the app that is there already" },
		{ "OLDER_SDK", "needs a newer system" },
		{ "NO_CERTIFICATES", "has no valid signature, the file is damaged or was changed" },
		{ "NOT_APK", "is not an app, or it is damaged" },
		{ "INVALID_APK", "is damaged or incomplete" },
		{ "Success", "installed" },
	};
	for (size_t i = 0; i < sizeof(known_codes) / sizeof(known_codes[0]); i++)
		if (strstr(answer, known_codes[i].code))
			return known_codes[i].text;
	return "";
}

static void tell(const struct app *a, const char *text, const char *answer)
{
	const char *folder = a->folder, *name = a->name;
	char path[560];
	nx2p_snprintf(path, sizeof(path), "%s/RESULT.txt", folder);
	FILE *f = fopen(path, "a");
	if (f) {
		fprintf(f, "%s: %s%s%s%s\n", name, text, *answer ? "  [" : "", answer, *answer ? "]" : "");
		fclose(f);
	}
	nx2p_log(NX2P_GUEST, NX2P_K, PH("APPS"), "RESULT", "%s: %s (%s)", name, text, answer);
}

/* A normal zygote can return to system_server while its child waits for
 * vold to create these directories. Here the fork must exec before the
 * parent can run again. Prepare just the missing package directories, with
 * the Android-assigned UID and inherited media group, before that fork.
 * Existing files, permissions and ownership are left to vold.
 *
 * An app may also come while the phone runs: from a store, from a file. Then
 * its first child waits, and no other app started any more. So it is done as
 * well when a child takes long (nx2_fork_waits). */
static void prepare_storage(void)
{
	const int flags = LKL_O_DIRECTORY | LKL_O_NOFOLLOW | LKL_O_RDONLY | LKL_O_CLOEXEC;
	const int users = lkl_sys_open("/data/user_de/0", flags, 0);
	if (users < 0)
		return;
	const int dirs[] = { lkl_sys_open("/data/media/0/Android/data", flags, 0),
			     lkl_sys_open("/data/media/0/Android/obb", flags, 0) };
	int made = 0, errors = 0;
	uint64_t buf[512];
	long n;
	while ((n = lkl_sys_getdents64(users, (void *)buf, sizeof(buf))) > 0) {
		for (long at = 0; at < n;) {
			struct lkl_linux_dirent64 *d = (void *)((char *)buf + at);
			at += d->d_reclen;
			if (d->d_name[0] == '.')
				continue;
			struct lkl_stat st;
			if (lkl_sys_newfstatat(users, d->d_name, &st, LKL_AT_SYMLINK_NOFOLLOW) ||
			    (st.st_mode & 0170000) != 0040000 || st.st_uid < 10000 || st.st_uid >= 20000)
				continue;
			for (int k = 0; k < 2; k++) {
				if (dirs[k] < 0)
					continue;
				long rc = lkl_sys_mkdirat(dirs[k], d->d_name, 0700);
				if (rc == -LKL_EEXIST)
					continue;
				if (!rc) {
					int fd = lkl_sys_openat(dirs[k], d->d_name, flags, 0);
					if (fd >= 0) {
						rc = lkl_sys_fchown(fd, st.st_uid, k ? 1079 : 1078);
						if (!rc)
							rc = lkl_sys_fchmod(fd, 02770);
						lkl_sys_close(fd);
					} else {
						rc = fd;
					}
				}
				if (rc)
					errors++;
				else
					made++;
			}
		}
	}
	for (int k = 0; k < 2; k++)
		if (dirs[k] >= 0)
			lkl_sys_close(dirs[k]);
	lkl_sys_close(users);
	if (made || errors)
		nx2p_log(NX2P_GUEST, NX2P_N, PH("APPS"), errors ? "WARN" : "INFO",
			 "private storage: %d new directories, %d errors", made, errors);
}

static _Atomic int storage_wanted;
static void fork_waits(int pid) { (void)pid; storage_wanted = 1; }

void apps_poll(void)
{
	if (!storage_wanted)
		return;
	storage_wanted = 0;
	prepare_storage();
}

static void hand_over(void *arg)
{
	(void)arg;
	/* an installer that ends early must not take this thread along */
	struct { uint64_t handler, flags, restorer, mask; } ignore = { 1, 0, 0, 0 };
	lkl_syscall(134, (long[6]){ 13 /* SIGPIPE */, (long)&ignore, 0, 8, 0, 0 });
	for (int i = 0; i < count && !stopping; i++) {
		const struct app *a = &apps[i];
		const char *bad = NULL;
		char from[900], pipe[64], line[1024] = "", k[240];
		for (int p = 0; p < (a->parts > 0 ? a->parts : 1) && !bad; p++) {
			nx2p_snprintf(pipe, sizeof(pipe), ROOM "/%d.%d", i, p);
			if (a->from_zip) {
				nx2p_snprintf(from, sizeof(from), "%s/%s", a->folder, a->name);
				bad = pass_zip(i, from, &a->zpart[p], pipe, line, sizeof(line));
			} else {
				if (a->parts > 0)
					nx2p_snprintf(from, sizeof(from), "%s/%s/%s", a->folder, a->name, a->part[p]);
				else
					nx2p_snprintf(from, sizeof(from), "%s/%s", a->folder, a->name);
				bad = pass(i, from, pipe, line, sizeof(line));
			}
		}
		for (int wait = 0; !line[0] && !stopping && wait < 6000; wait++) {
			if (!answer(i, line, sizeof(line)))
				nx2h_sleep_ns(100000000);
		}
		if (stopping && !line[0])
			break;   /* again with the next start */
		const char *said = meaning(line);
		tell(a, *said ? said : bad && *bad ? bad : line[0] ? "refused" : "no answer from the phone", line);
		/* only what the installer decided: after a breakdown, or once there is room, it comes again */
		if (a->parts != 0 && !strncmp(line, "Success", 7)) {
			key(a, k, sizeof(k));
			(void)put(KNOWN, k, LKL_O_APPEND);
		}
		if (!strncmp(line, "Success", 7))
			prepare_storage();
		lkl_sys_sync();
	}
}

static void scan_folder(const char *folder, const char *all, int create)
{
	char path[560];
	if (!create && access(folder, F_OK))
		return;
	if (mkdir(folder, 0777) && errno != EEXIST) {
		nx2p_log(NX2P_GUEST, NX2P_K, PH("APPS"), "WARN", "no folder %s (errno %d)", folder, errno);
		return;
	}
	nx2p_snprintf(path, sizeof(path), "%s/README.txt", folder);
	FILE *f = access(path, F_OK) ? fopen(path, "w") : NULL;
	if (f) {
		fputs("Installing your own apps\n\n"
		      "1. Copy an APK, XAPK, APKS or APKM file here: switch/" NX2P_FOLDER "/apps/\n"
		      "   An app of several APK files can also have a folder of its own in apps/:\n"
		      "   apps/My Game/base.apk, apps/My Game/split_config.arm64_v8a.apk, ...\n"
		      "2. Start NX2Phone. After the home screen it is installed. X shows all apps.\n"
		      "3. What became of it is in apps/RESULT.txt.\n\n"
#ifdef NX2P_DEV
		      "switch/NX2Phone/apps/ can still be used as well.\n"
#endif
		      "Only apps with 64-bit code (arm64-v8a) or without any native code run. There are no Google services here.\n"
		      "Apps are not shielded from each other here: only install what you trust.\n", f);
		fclose(f);
	}
	DIR *d = opendir(folder);
	const int before = count;
	for (struct dirent *e; d && count < APPS && (e = readdir(d));) {
		struct app *a = &apps[count];
		if (e->d_name[0] == '.' || !look(a, folder, e->d_name))
			continue;
		int duplicate = 0;
		for (int j = 0; j < count; ++j)
			if (a->size == apps[j].size && a->stamp == apps[j].stamp && a->parts == apps[j].parts)
				duplicate = 1;
		if (!duplicate && !known(all, a))
			count++;
		else
			nx2p_log(NX2P_GUEST, NX2P_N, PH("APPS"), "INFO", "%s: %s", a->name,
				 duplicate ? "already queued" : "already installed");
	}
	if (d)
		closedir(d);
	nx2p_log(NX2P_GUEST, NX2P_N, PH("APPS"), "INFO", "%d new in %s", count - before, folder);
}

void apps_start(void)
{
	nx2_fork_waits = fork_waits;
	prepare_storage();
	char path[560], line[512];
	count = 0;
	apps = calloc(APPS, sizeof(*apps));
	char *all = get(KNOWN);
	if (apps) {
#if defined(NX2_SWITCH2) && defined(NX2P_FOLDER)
		nx2p_snprintf(folders[0], sizeof(folders[0]), "sdmc:/switch/" NX2P_FOLDER "/apps");
#else
		nx2p_snprintf(folders[0], sizeof(folders[0]), "%s-Dev/apps", nx2h_app_dir());
#endif
		nx2p_snprintf(folders[1], sizeof(folders[1]), "%s/apps", nx2h_app_dir());
		scan_folder(folders[0], all, 1);
		if (strcmp(folders[0], folders[1]))     /* the release has only one */
			scan_folder(folders[1], all, 0);
	}
	free(all);
	/* the phone's side: the list, and a pipe for each file */
	lkl_sys_mkdir(ROOM, 0700);
	give(ROOM);
	lkl_sys_unlink(ROOM "/list");
	lkl_sys_unlink(ROOM "/result");
	long bad = apps ? 0 : -LKL_ENOMEM;
	for (int i = 0; i < count && !bad; i++) {
		const struct app *a = &apps[i];
		nx2p_snprintf(line, sizeof(line), "%d\t%d\t%llu\t%s\n", i, a->parts, a->size, a->name);
		bad = put(ROOM "/list", line, LKL_O_APPEND);
		nx2p_snprintf(path, sizeof(path), ROOM "/%d.parts", i);
		lkl_sys_unlink(path);
		for (int p = 0; p < (a->parts > 0 ? a->parts : 1) && !bad; p++) {
			char pipe[64];
			nx2p_snprintf(pipe, sizeof(pipe), ROOM "/%d.%d", i, p);
			lkl_sys_unlink(pipe);
			bad = lkl_sys_mknod(pipe, LKL_S_IFIFO | 0600, 0);
			give(pipe);
			nx2p_snprintf(line, sizeof(line), "%d\t%llu\t%s\n", p, a->parts > 0 ? a->part_size[p] : a->size, a->parts > 0 ? a->part[p] : "base.apk");
			if (!bad)
				bad = put(path, line, LKL_O_APPEND);
		}
		give(path);
	}
	give(ROOM "/list");
	nx2p_log(NX2P_GUEST, NX2P_K, PH("APPS"), bad ? "ERROR" : "INFO", "%d queued (%ld)", count, bad);
	if (!count || bad) {
		lkl_sys_unlink(ROOM "/list");
		return;
	}
	stage_say("%d app%s of yours: installed after the home screen", count, count == 1 ? "" : "s");
	stopping = 0;
	running = !nx2h_thread_create(&thread, hand_over, NULL, NULL, 256 * 1024, -1);
	if (!running) {
		lkl_sys_unlink(ROOM "/list");
		nx2p_log(NX2P_GUEST, NX2P_K, PH("APPS"), "ERROR", "could not start APK transfer");
	}
}

void apps_stop(void)
{
	nx2_fork_waits = NULL;
	stopping = 1;
	if (running)
		nx2h_thread_join(thread);
	running = 0;
	free(apps);
	apps = NULL;
	count = 0;
}
