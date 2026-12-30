/* SPDX-License-Identifier: GPL-2.0-or-later
 * The developer's way in over the local network (bridge.h). The handshake and
 * the way the sockets are used come from NX2PC's bridge, where the console has
 * proved them.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "bridge.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>

#include "nx2host.h"
#include "nx2p_log.h"
#include "nx2p_commit.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#define PHASE "BRIDGE"
#define NOTE(...) nx2p_log(NX2P_RUNTIME, NX2P_N, PHASE, "INFO", __VA_ARGS__)
#define TROUBLE(...) nx2p_log(NX2P_RUNTIME, NX2P_K, PHASE, "WARN", __VA_ARGS__)
enum {
	USERS = 4,                      /* one follows the log, one runs a command, two are left */
	LINE_BYTES = 12288,             /* a script for the shell, percent-encoded */
	PIECE = 32768,
	CARD_PIECE = 512 << 10,         /* the card takes few large pieces faster than many small ones */
	LOG_PIECE = 256 << 10,
	IDLE_S = 60,                    /* a connection without a request ends after this */
	TEE_BYTES = 8 << 20,            /* about half an hour of the phone's log */
};

struct user {
	int used;                       /* taken; its thread is not joined yet */
	int done;                       /* its thread is through */
	int leave;                      /* it has to come to an end, whatever it waits for */
	int fd;
	nx2h_thread_t thread;
	char peer[24];
};

static struct {
	const struct nx2p_bridge_ops *ops;
	char app[160], diag[160], release[160];
	unsigned char key[32];
	int run, started;
	nx2h_thread_t thread;
	int listener, beacon;
	uint32_t ip;                    /* listens there */
	struct user user[USERS];
	char *tee;
} B = { .listener = -1, .beacon = -1 };

/* ---- the encrypted stream ---- */
/* mbedTLS asks for the 5 bytes of a record's head first and then for the rest.
 * Every receive is a call of the console's network service, 30 ms at worst, so
 * it is served from a buffer. */
struct stream {
	mbedtls_ssl_context ssl;
	mbedtls_ssl_config conf;
	mbedtls_ctr_drbg_context random;
	const struct user *u;
	int fd;
	size_t at, len;
	unsigned char in[65536];
};

static int entropy(void *ctx, unsigned char *out, size_t len)
{
	(void)ctx;
	nx2h_random(out, len);
	return 0;
}

static int net_send(void *ctx, const unsigned char *data, size_t n)
{
	struct stream *s = ctx;
	ssize_t w = send(s->fd, data, n, MSG_NOSIGNAL);
	if (w >= 0)
		return (int)w;
	return errno == EINTR ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int net_receive(void *ctx, unsigned char *out, size_t n)
{
	struct stream *s = ctx;
	if (s->at == s->len) {
		ssize_t r = recv(s->fd, s->in, sizeof(s->in), 0);
		if (r < 0)
			return errno == EINTR ? MBEDTLS_ERR_SSL_WANT_READ :
			       errno == EAGAIN || errno == EWOULDBLOCK ? MBEDTLS_ERR_SSL_TIMEOUT : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
		if (!r)
			return 0;
		s->at = 0;
		s->len = (size_t)r;
	}
	if (n > s->len - s->at)
		n = s->len - s->at;
	memcpy(out, s->in + s->at, n);
	s->at += n;
	return (int)n;
}

static int put(struct stream *s, const void *data, size_t n)
{
	const unsigned char *p = data;
	while (n) {
		int w = mbedtls_ssl_write(&s->ssl, p, n);
		if (w == MBEDTLS_ERR_SSL_WANT_READ || w == MBEDTLS_ERR_SSL_WANT_WRITE)
			continue;
		if (w <= 0)
			return -1;
		p += w;
		n -= (size_t)w;
	}
	return 0;
}

static int get(struct stream *s, void *data, size_t n)
{
	unsigned char *p = data;
	while (n) {
		int r = mbedtls_ssl_read(&s->ssl, p, n);
		if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
			continue;
		if (r <= 0)
			return -1;
		p += r;
		n -= (size_t)r;
	}
	return 0;
}

/* -1: the connection is gone, or the line is longer than allowed */
static int get_line(struct stream *s, char *line, size_t size)
{
	for (size_t n = 0; n < size; n++) {
		if (get(s, line + n, 1))
			return -1;
		if (line[n] == '\n') {
			line[n] = 0;
			return 0;
		}
	}
	return -1;
}

static int answer(struct stream *s, const void *data, size_t n)
{
	char head[32];
	int l = nx2p_snprintf(head, sizeof(head), "OK %zu\n", n);
	return put(s, head, (size_t)l) || (n && put(s, data, n)) ? -1 : 0;
}

static int refuse(struct stream *s, const char *why)
{
	char line[200];
	int l = nx2p_snprintf(line, sizeof(line), "ERR %.180s\n", why);
	return put(s, line, (size_t)l);
}

/* ---- files: on the card, or in the phone ---- */
struct file {
	FILE *card;
	int fd;                         /* in the phone; -1: on the card */
	char path[400];
};

/* The path on the card, or -1: only our folders, nothing above them. "release" is the edition without a connection to
 * the PC, which lies beside this one and is not running now. What its user has in it, disk/data.*, is not to be had. */
static const struct { const char *name; const char *folder; } roots[] = {
	{ "app", B.app }, { "diag", B.diag }, { "release", B.release },
};

static const char *root_of(const char *name, const char **rest)
{
	for (size_t i = 0; i < sizeof(roots) / sizeof(*roots); i++) {
		const size_t l = strlen(roots[i].name);
		if (!strncmp(name, roots[i].name, l) && (!name[l] || name[l] == '/') && roots[i].folder[0]) {
			*rest = name + l;
			return roots[i].folder;
		}
	}
	return NULL;
}

static int on_card(const char *name, char *out, size_t size)
{
	const char *rest, *root = root_of(name, &rest);
	if (!root || (root == B.release && !strncasecmp(rest, "/disk/data", 10)))
		return -1;
	for (const char *p = rest; *p; p++) {
		if ((unsigned char)*p < 0x20 || *p == 0x7f || *p == '\\' || *p == ':')
			return -1;
		/* no empty name, no "." and no ".." */
		if (*p == '/') {
			size_t l = strcspn(p + 1, "/");
			if (!l || (l == 1 && p[1] == '.') || (l == 2 && p[1] == '.' && p[2] == '.'))
				return -1;
		}
	}
	return (size_t)nx2p_snprintf(out, size, "%s%s", root, rest) < size ? 0 : -1;
}

static const char *file_open(struct file *f, const char *name, int write)
{
	f->card = NULL;
	f->fd = -1;
	if (name[0] == '/') {
		if (strlen(name) >= sizeof(f->path))
			return "this path is too long";
		nx2p_snprintf(f->path, sizeof(f->path), "%s", name);
		f->fd = B.ops->open(f->path, write);
		return f->fd >= 0 ? NULL : write ? "the phone does not take the file" : "no such file in the phone";
	}
	if (on_card(name, f->path, sizeof(f->path)))
		return "this path is not allowed";
	if (write) {                    /* the folders above it */
		const char *rest, *root = root_of(name, &rest);
		for (char *p = f->path + strlen(root) + 1; (p = strchr(p, '/')); *p++ = '/') {
			*p = 0;
			mkdir(f->path, 0777);
		}
	}
	f->card = fopen(f->path, write ? "wb" : "rb");
	return f->card ? NULL : write ? "the card does not take the file" : "no such file on the card";
}

static long file_io(struct file *f, void *buf, size_t n, int write)
{
	if (!f->card)
		return B.ops->io(f->fd, buf, n, write);
	size_t r = write ? fwrite(buf, 1, n, f->card) : fread(buf, 1, n, f->card);
	return r || !ferror(f->card) ? (long)r : -1;
}

static int file_close(struct file *f, int sync)
{
	if (!f->card)
		return B.ops->close(f->fd, sync);
	int bad = sync && (fflush(f->card) || fsync(fileno(f->card)));
	return fclose(f->card) || bad ? -1 : 0;
}

static int send_file(struct stream *s, const char *name, long long from)
{
	struct file f;
	const char *bad = file_open(&f, name, 0);
	if (bad)
		return refuse(s, bad);
	long long size;
	if (f.card) {
		struct stat st;
		size = fstat(fileno(f.card), &st) || !S_ISREG(st.st_mode) || fseeko(f.card, 0, SEEK_END) ? -1 : ftello(f.card);
		if (from > size)
			from = size;
		if (size < 0 || from < 0 || fseeko(f.card, from, SEEK_SET)) {
			(void)file_close(&f, 0);
			return refuse(s, "this is no file, or it has no such place");
		}
	} else {
		size = B.ops->size(f.fd);
		from = 0;
	}
	char *buf = malloc(PIECE);
	int rc = -1;
	if (!buf) {
		rc = refuse(s, "no memory");
	} else if (!f.card && size <= 0) {
		/* /proc and /sys do not say how long their files are */
		size_t n = 0, room = 1 << 20;
		char *all = malloc(room);
		for (long r; all && n < room && (r = file_io(&f, all + n, room - n, 0)) > 0;)
			n += (size_t)r;
		rc = all ? answer(s, all, n) : refuse(s, "no memory");
		free(all);
	} else {
		int l = nx2p_snprintf(buf, PIECE, "OK %lld\n", size - from);
		rc = put(s, buf, (size_t)l);
		for (long long left = size - from; !rc && left > 0;) {
			long r = file_io(&f, buf, left < PIECE ? (size_t)left : PIECE, 0);
			if (r <= 0) {   /* it got shorter, but its length is said already */
				r = left < PIECE ? (long)left : PIECE;
				memset(buf, 0, (size_t)r);
			}
			rc = put(s, buf, (size_t)r);
			left -= r;
		}
	}
	free(buf);
	(void)file_close(&f, 0);
	return rc;
}

/* First beside the old one, and only what arrived whole takes its place. */
static int take_file(struct stream *s, const char *name, unsigned long long size, const char *want)
{
	struct file f = { .fd = -1 };
	char part[420], got[65] = "";
	/* the name itself has to be allowed: with something behind it ".." is none any more */
	const char *bad = strlen(name) + sizeof(".part") > sizeof(f.path) ? "this path is too long" :
			  name[0] != '/' && on_card(name, f.path, sizeof(f.path)) ? "this path is not allowed" : NULL;
	nx2p_snprintf(part, sizeof(part), "%s.part", name);
	if (!bad)
		bad = file_open(&f, part, 1);
	const int there = !bad;
	const size_t piece = name[0] == '/' ? PIECE : CARD_PIECE;
	unsigned char *buf = malloc(piece), digest[32];
	mbedtls_sha256_context sha;
	mbedtls_sha256_init(&sha);
	mbedtls_sha256_starts_ret(&sha, 0);
	if (!buf)
		return -1;              /* nowhere to put what is already on its way */
	for (unsigned long long left = size; left;) {
		size_t n = left < piece ? (size_t)left : piece;
		if (get(s, buf, n)) {
			free(buf);
			if (there)
				(void)file_close(&f, 0);
			return -1;
		}
		mbedtls_sha256_update_ret(&sha, buf, n);
		for (size_t done = 0; !bad && done < n;) {
			long w = file_io(&f, buf + done, n - done, 1);
			if (w <= 0)
				bad = "writing failed, is there no room left?";
			else
				done += (size_t)w;
		}
		left -= n;
	}
	free(buf);
	mbedtls_sha256_finish_ret(&sha, digest);
	mbedtls_sha256_free(&sha);
	for (int i = 0; i < 32; i++)
		nx2p_snprintf(got + 2 * i, 3, "%02x", digest[i]);
	if (there && file_close(&f, 1) && !bad)
		bad = "writing failed, is there no room left?";
	if (!bad && strcmp(got, want))
		bad = "the checksum is not right";
	if (!bad) {
		char to[400];
		nx2p_snprintf(to, sizeof(to), "%.*s", (int)(strlen(f.path) - 5), f.path);
		if (!f.card)
			bad = B.ops->rename(f.path, to) ? "renaming failed" : NULL;
		else                    /* FAT does not rename over a file */
			bad = (remove(to) && errno != ENOENT) || rename(f.path, to) ? "renaming failed" : NULL;
	}
	if (bad) {
		if (there && f.card)
			remove(f.path);
		TROUBLE("PUT %s: %s", name, bad);
		return refuse(s, bad);
	}
	NOTE("PUT %s: %llu bytes, sha256 %.16s", name, size, got);
	return answer(s, got, 64);
}

/* Files of the phone are read and written where its kernel may be called. */
struct transfer {
	struct stream *s;
	const char *name, *want;        /* want: the checksum, NULL: to the PC */
	unsigned long long n;           /* bytes to come, or where to begin */
	int rc;
};

static void transfer_main(void *arg)
{
	struct transfer *t = arg;
	t->rc = t->want ? take_file(t->s, t->name, t->n, t->want) : send_file(t->s, t->name, (long long)t->n);
}

static int transfer(struct stream *s, const char *name, unsigned long long n, const char *want)
{
	struct transfer t = { s, name, want, n, -1 };
	if (name[0] != '/')
		transfer_main(&t);
	else if (!B.ops->in_phone || B.ops->in_phone(transfer_main, &t))
		return want ? -1 : refuse(s, "the phone does not run");   /* what comes after PUT is nobody's: hang up */
	return t.rc;
}

/* The checksum of a file on the card: an update is compared with the PC without sending it back */
static int send_sum(struct stream *s, const char *name)
{
	char path[400], got[65];
	unsigned char *buf = NULL, digest[32];
	FILE *f = on_card(name, path, sizeof(path)) ? NULL : fopen(path, "rb");
	mbedtls_sha256_context sha;
	if (!f || !(buf = malloc(CARD_PIECE))) {
		if (f)
			fclose(f);
		return refuse(s, "no such file on the card");
	}
	mbedtls_sha256_init(&sha);
	mbedtls_sha256_starts_ret(&sha, 0);
	for (size_t n; (n = fread(buf, 1, CARD_PIECE, f));)
		mbedtls_sha256_update_ret(&sha, buf, n);
	mbedtls_sha256_finish_ret(&sha, digest);
	mbedtls_sha256_free(&sha);
	const int bad = ferror(f);
	fclose(f);
	free(buf);
	for (int i = 0; i < 32; i++)
		nx2p_snprintf(got + 2 * i, 3, "%02x", digest[i]);
	return bad ? refuse(s, "reading failed") : answer(s, got, 64);
}

static int list_folder(struct stream *s, const char *name)
{
	char path[400];
	DIR *d = on_card(name, path, sizeof(path)) ? NULL : opendir(path);
	enum { MOST = 256 << 10 };
	char *out = d ? malloc(MOST) : NULL;
	size_t n = 0;
	if (!out) {
		if (d)
			closedir(d);
		return refuse(s, "no such folder on the card");
	}
	for (struct dirent *e; (e = readdir(d)) && n + 400 < MOST;) {
		char full[700];
		struct stat st;
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		nx2p_snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
		if (!stat(full, &st))
			n += (size_t)nx2p_snprintf(out + n, MOST - n, "%c %lld %s\n", S_ISDIR(st.st_mode) ? 'd' : 'f', (long long)st.st_size, e->d_name);
	}
	closedir(d);
	int rc = answer(s, out, n);
	free(out);
	return rc;
}

/* The log from a position on. If there is nothing new, waits up to ms for it,
 * so whoever follows it does not have to ask all the time. */
static int send_log(struct stream *s, uint64_t off, int ms)
{
	char *b = malloc(LOG_PIECE + 64);
	uint64_t from = 0, end = 0;
	size_t n = 0;
	if (!b)
		return refuse(s, "no memory");
	for (int waited = 0; !(n = nx2p_log_tee_read(off, b + 64, LOG_PIECE, &from, &end)) && waited < ms && waited < IDLE_S * 1000 &&
	     __atomic_load_n(&B.run, __ATOMIC_ACQUIRE) && !__atomic_load_n(&s->u->leave, __ATOMIC_ACQUIRE); waited += 25)
		nx2h_sleep_ns(25000000);
	char head[64];
	int l = nx2p_snprintf(head, sizeof(head), "%llu %llu\n", (unsigned long long)from, (unsigned long long)end);
	memcpy(b + 64 - l, head, (size_t)l);
	int rc = answer(s, b + 64 - l, n + (size_t)l);
	free(b);
	return rc;
}

static int info(struct stream *s)
{
	char b[4096];
	uint64_t from, end;
	(void)nx2p_log_tee_read(UINT64_MAX, b, 0, &from, &end);
	size_t n = (size_t)nx2p_snprintf(b, sizeof(b), "app=%s\nbuild=%s\nrun=%u\nuptime_ms=%llu\nlog_bytes=%llu\n", NX2P_NAME, NX2P_BUILD_ID,
					 nx2p_log_run(), (unsigned long long)(nx2p_now_ns() / 1000000), (unsigned long long)end);
	if (B.ops->status)
		n += B.ops->status(b + n, sizeof(b) - n);
	return answer(s, b, n);
}

/* ---- a connection ---- */
static void decode(char *s)
{
	char *o = s;
	for (; *s; s++) {
		if (*s == '%' && s[1] && s[2]) {
			char h[3] = { s[1], s[2], 0 };
			*o++ = (char)strtol(h, NULL, 16);
			s += 2;
		} else {
			*o++ = *s;
		}
	}
	*o = 0;
}

static int one_request(struct stream *s, char *line, const char *peer)
{
	char *arg[8] = { 0 }, *save = NULL;
	int n = 0;
	for (char *t = strtok_r(line, " ", &save); t && n < 8; t = strtok_r(NULL, " ", &save))
		arg[n++] = t;
	if (!n)
		return 0;
	for (int i = 1; i < n; i++)
		decode(arg[i]);
	const char *c = arg[0];
	/* whoever follows the log asks for it all the time: that line would make it longer each time */
	if (strcmp(c, "LOG") && strcmp(c, "INFO"))
		NOTE("%s: %s %.120s", peer, c, n > 1 ? arg[1] : "");
	if (!strcmp(c, "INFO"))
		return info(s);
	if (!strcmp(c, "LOG"))
		return send_log(s, n > 1 ? strtoull(arg[1], NULL, 10) : 0, n > 2 ? atoi(arg[2]) : 0);
	if (!strcmp(c, "LS") && n == 2)
		return list_folder(s, arg[1]);
	if (!strcmp(c, "SUM") && n == 2)
		return send_sum(s, arg[1]);
	if (!strcmp(c, "GET") && n >= 2)
		return transfer(s, arg[1], n > 2 ? strtoull(arg[2], NULL, 10) : 0, NULL);
	if (!strcmp(c, "PUT"))
		return n == 4 && strlen(arg[3]) == 64 ? transfer(s, arg[1], strtoull(arg[2], NULL, 10), arg[3]) : -1;
	struct nx2p_bridge_answer a = { 0 };
	if (!B.ops->command || !B.ops->command(&a, n, arg))
		return refuse(s, "unknown command");
	int rc = a.error[0] ? refuse(s, a.error) : answer(s, a.data, a.size);
	free(a.data);
	return rc;
}

static int which_key(void *ctx, mbedtls_ssl_context *ssl, const unsigned char *name, size_t n)
{
	(void)ctx;
	return n == 8 && !memcmp(name, "nx2phone", 8) ? mbedtls_ssl_set_hs_psk(ssl, B.key, sizeof(B.key)) : -1;
}

static void serve(void *arg)
{
	static const int suites[] = { MBEDTLS_TLS_ECDHE_PSK_WITH_CHACHA20_POLY1305_SHA256, 0 };
	struct user *u = arg;
	struct stream *s = calloc(1, sizeof(*s));
	char *line = malloc(LINE_BYTES);
	nx2p_thread_name("bridge");
	if (!s || !line)
		goto out;
	s->fd = u->fd;
	s->u = u;
	struct timeval limit = { IDLE_S, 0 };
	setsockopt(u->fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
	setsockopt(u->fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));      /* a PC that is gone takes nothing any more */
	mbedtls_ssl_init(&s->ssl);
	mbedtls_ssl_config_init(&s->conf);
	mbedtls_ctr_drbg_init(&s->random);
	int rc = mbedtls_ctr_drbg_seed(&s->random, entropy, NULL, (const unsigned char *)"nx2phone", 8);
	if (!rc)
		rc = mbedtls_ssl_config_defaults(&s->conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
	if (!rc) {
		mbedtls_ssl_conf_rng(&s->conf, mbedtls_ctr_drbg_random, &s->random);
		mbedtls_ssl_conf_ciphersuites(&s->conf, suites);
		mbedtls_ssl_conf_min_version(&s->conf, MBEDTLS_SSL_MAJOR_VERSION_3, MBEDTLS_SSL_MINOR_VERSION_3);
		mbedtls_ssl_conf_psk_cb(&s->conf, which_key, NULL);
		rc = mbedtls_ssl_setup(&s->ssl, &s->conf);
	}
	if (!rc) {
		mbedtls_ssl_set_bio(&s->ssl, s, net_send, net_receive, NULL);
		do
			rc = mbedtls_ssl_handshake(&s->ssl);
		while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
	}
	if (rc) {
		TROUBLE("%s was turned away (%#x)", u->peer, -rc);
	} else {
		NOTE("%s is connected", u->peer);
		while (__atomic_load_n(&B.run, __ATOMIC_ACQUIRE) && !get_line(s, line, LINE_BYTES) && strcmp(line, "BYE") &&
		       !one_request(s, line, u->peer))
			;
		mbedtls_ssl_close_notify(&s->ssl);
	}
	mbedtls_ssl_free(&s->ssl);
	mbedtls_ssl_config_free(&s->conf);
	mbedtls_ctr_drbg_free(&s->random);
out:
	free(line);
	free(s);
	nx2p_thread_done();
	__atomic_store_n(&u->done, 1, __ATOMIC_RELEASE);
}

/* ---- who listens ---- */
static void collect(int all)
{
	for (int i = 0; i < USERS; i++) {
		struct user *u = &B.user[i];
		if (!u->used || !(all || __atomic_load_n(&u->done, __ATOMIC_ACQUIRE)))
			continue;
		if (all) {
			__atomic_store_n(&u->leave, 1, __ATOMIC_RELEASE);
			shutdown(u->fd, SHUT_RDWR);   /* it may wait for a request */
		}
		nx2h_thread_join(u->thread);
		close(u->fd);
		u->used = 0;
	}
}

void nx2p_bridge_hang_up(void)
{
	for (int i = 0; i < USERS; i++)
		if (B.user[i].used && !__atomic_load_n(&B.user[i].done, __ATOMIC_ACQUIRE)) {
			__atomic_store_n(&B.user[i].leave, 1, __ATOMIC_RELEASE);
			shutdown(B.user[i].fd, SHUT_RDWR);
		}
}

static void closed(void)
{
	if (B.listener >= 0)
		close(B.listener);
	if (B.beacon >= 0)
		close(B.beacon);
	B.listener = B.beacon = -1;
}

static int opened(void)
{
	int one = 1, in = 512 << 10, out = 256 << 10;
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(NX2P_BRIDGE_PORT), .sin_addr.s_addr = INADDR_ANY };
	B.listener = socket(AF_INET, SOCK_STREAM, 0);
	if (B.listener < 0 || B.listener >= FD_SETSIZE)
		goto fail;
	setsockopt(B.listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	/* before listen(): how much may be on its way is settled with the first packet of a connection */
	setsockopt(B.listener, SOL_SOCKET, SO_RCVBUF, &in, sizeof(in));
	setsockopt(B.listener, SOL_SOCKET, SO_SNDBUF, &out, sizeof(out));
	int flags = fcntl(B.listener, F_GETFL, 0);
	if (flags < 0 || fcntl(B.listener, F_SETFL, flags | O_NONBLOCK) < 0 || bind(B.listener, (struct sockaddr *)&a, sizeof(a)) ||
	    listen(B.listener, 2))
		goto fail;
	B.beacon = socket(AF_INET, SOCK_DGRAM, 0);
	if (B.beacon >= 0)
		setsockopt(B.beacon, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
	return 0;
fail:
	closed();
	return -1;
}

static void announce(void)
{
	char b[120];
	struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(NX2P_BRIDGE_BEACON), .sin_addr.s_addr = htonl(INADDR_BROADCAST) };
	int l = nx2p_snprintf(b, sizeof(b), "NX2PHONE-DEV %s port=%d run=%u\n", NX2P_BUILD_ID, NX2P_BRIDGE_PORT, nx2p_log_run());
	if (B.beacon >= 0)
		(void)sendto(B.beacon, b, (size_t)l, 0, (struct sockaddr *)&to, sizeof(to));
}

static void welcome(void)
{
	struct sockaddr_in from;
	socklen_t l = sizeof(from);
	int fd = accept(B.listener, (struct sockaddr *)&from, &l);
	if (fd < 0)
		return;
	int flags = fcntl(fd, F_GETFL, 0);      /* it may have inherited the listener's */
	struct user *u = NULL;
	collect(0);
	for (int i = 0; i < USERS && !u; i++)
		if (!B.user[i].used)
			u = &B.user[i];
	if (!u || flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) < 0) {
		close(fd);
		return;
	}
	const unsigned char *ip = (const unsigned char *)&from.sin_addr.s_addr;
	nx2p_snprintf(u->peer, sizeof(u->peer), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
	u->fd = fd;
	u->done = u->leave = 0;
	u->used = 1;
	if (nx2h_thread_create(&u->thread, serve, u, NULL, 128 * 1024, -1)) {
		u->used = 0;
		close(fd);
	}
}

static void listen_main(void *arg)
{
	(void)arg;
	uint64_t looked = 0;
	int network = 0;
	nx2p_thread_name("bridge");
	while (__atomic_load_n(&B.run, __ATOMIC_ACQUIRE)) {
		const uint64_t now = nx2h_monotonic_ns();
		if (!network && !(network = !B.ops->network())) {
			nx2h_sleep_ns(2000000000);
			continue;
		}
		if (!looked || now - looked >= 2000000000ULL) {
			looked = now;
			const uint32_t ip = B.ops->address();
			if (ip != B.ip) {   /* after the console slept, the old socket hears nothing any more */
				closed();
				collect(1);
				B.ip = 0;
				if (ip && !opened()) {
					const unsigned char *p = (const unsigned char *)&ip;
					B.ip = ip;
					nx2p_log(NX2P_RUNTIME, NX2P_K, PHASE, "OK", "a PC with the key can connect to %u.%u.%u.%u:%d", p[0], p[1], p[2], p[3], NX2P_BRIDGE_PORT);
				}
			}
			announce();
		}
		collect(0);
		if (B.listener < 0) {
			nx2h_sleep_ns(500000000);
			continue;
		}
		fd_set set;
		struct timeval tv = { 0, 500000 };
		FD_ZERO(&set);
		FD_SET(B.listener, &set);
		int r = select(B.listener + 1, &set, NULL, NULL, &tv);
		if (r > 0)
			welcome();
		else if (r < 0 && errno != EINTR)
			B.ip = 0;       /* opens it again */
	}
	closed();
	collect(1);
	nx2p_thread_done();
}

int nx2p_bridge_users(void)
{
	int n = 0;
	for (int i = 0; i < USERS; i++)
		n += B.user[i].used && !B.user[i].done;
	return n;
}

int nx2p_bridge_start(const struct nx2p_bridge_ops *ops, const char *app, const char *diag)
{
	char path[220];
	if (B.started)
		return 0;
	B.ops = ops;
	nx2p_snprintf(B.app, sizeof(B.app), "%s", app);
	const size_t l = strlen(app);
	if (l > 4 && !strcmp(app + l - 4, "-Dev"))
		nx2p_snprintf(B.release, sizeof(B.release), "%.*s", (int)(l - 4), app);
	nx2p_snprintf(B.diag, sizeof(B.diag), "%s", diag);
	nx2p_snprintf(path, sizeof(path), "%s/bridge/key", app);
	FILE *f = fopen(path, "rb");
	const int whole = f && fread(B.key, 1, sizeof(B.key), f) == sizeof(B.key);
	if (f)
		fclose(f);
	if (!whole) {
		nx2p_log(NX2P_RUNTIME, NX2P_K, PHASE, "INFO", "off: no key in %s (tools/dev/nx2phone.py makes one)", path);
		return -1;
	}
	if ((B.tee = malloc(TEE_BYTES)))
		nx2p_log_tee(B.tee, TEE_BYTES);
	B.ip = 0;
	B.run = 1;
	if (!B.tee || nx2h_thread_create(&B.thread, listen_main, NULL, NULL, 64 * 1024, -1)) {
		B.run = 0;
		nx2p_log_tee(NULL, 0);
		free(B.tee);
		B.tee = NULL;
		TROUBLE("off: no memory or no thread for it");
		return -1;
	}
	B.started = 1;
	return 0;
}

void nx2p_bridge_stop(void)
{
	if (!B.started)
		return;
	__atomic_store_n(&B.run, 0, __ATOMIC_RELEASE);
	nx2h_thread_join(B.thread);
	B.started = 0;
	nx2p_log_tee(NULL, 0);
	free(B.tee);
	B.tee = NULL;
	mbedtls_platform_zeroize(B.key, sizeof(B.key));
}
