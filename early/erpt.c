/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone - Horizon's error reports, read only.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * When a program faults and nobody handles it, Horizon writes a report with
 * its own service (erpt): maybe the registers, maybe a stack trace. What is
 * in one on the Switch 2 is not documented; this prints whatever is there and
 * keeps the raw file. It only lists, opens and reads. There is no call in
 * here that changes or deletes a report.
 *
 * The way to the service is kaiHEN's: its session on ldr:ro leads to a
 * service manager session that may open erpt:r. The numbers of the commands
 * and the layout of the list are those that the homebrew KaiClear uses on
 * firmware 23 (its console test is still open, so is this one).
 */
#include "post_mortem.h"

#include <string.h>

#include "nx2p_log.h"
#include "nx2p_plat.h"

#define PH(x) NX2P_STAGE "." x

/* ---- MessagePack to text, also tested on the PC ---- */
struct mp { const uint8_t *d; size_t n, p; };

static int mp_big(struct mp *m, int bytes, uint64_t *v)
{
	*v = 0;
	if (m->n - m->p < (size_t)bytes)
		return -1;
	while (bytes--)
		*v = *v << 8 | m->d[m->p++];
	return 0;
}

struct text { char *p; size_t size, n; };
static void put(struct text *t, const char *s)
{
	for (; *s && t->n + 1 < t->size; s++)
		t->p[t->n++] = *s;
	t->p[t->n] = 0;
}
static void put_bytes(struct text *t, const uint8_t *b, size_t n, int as_text)
{
	char h[4];
	for (size_t i = 0; i < n; i++) {
		if (as_text) {
			h[0] = b[i] >= 0x20 && b[i] < 0x7f ? (char)b[i] : '?';
			h[1] = 0;
		} else {
			nx2p_snprintf(h, sizeof(h), "%02x", b[i]);
		}
		if (t->n + 40 > t->size) {
			nx2p_snprintf(t->p + t->n, t->size - t->n, "...(%zu bytes)", n);
			t->n += strlen(t->p + t->n);
			return;
		}
		put(t, h);
	}
}

/* one value as text; maps and arrays with their contents. -1: broken data */
static int mp_value(struct mp *m, struct text *t, int depth)
{
	uint64_t v, n = 0;
	char b[48];
	if (m->p >= m->n || depth > 8)
		return -1;
	uint8_t c = m->d[m->p++];
	int kind = 0;   /* 1 text, 2 bytes, 3 array, 4 map, 5 extension */
	if (c <= 0x7f || c >= 0xe0) {
		nx2p_snprintf(b, sizeof(b), "%d", c <= 0x7f ? c : (int8_t)c);
	} else if (c >= 0xa0 && c <= 0xbf) {
		kind = 1;
		n = c & 31;
	} else if (c >= 0x90 && c <= 0x9f) {
		kind = 3;
		n = c & 15;
	} else if (c >= 0x80 && c <= 0x8f) {
		kind = 4;
		n = c & 15;
	} else if (c == 0xc0) {
		nx2p_snprintf(b, sizeof(b), "nil");
	} else if (c == 0xc2 || c == 0xc3) {
		nx2p_snprintf(b, sizeof(b), "%s", c == 0xc3 ? "true" : "false");
	} else if (c >= 0xcc && c <= 0xcf) {
		if (mp_big(m, 1 << (c - 0xcc), &v))
			return -1;
		nx2p_snprintf(b, sizeof(b), v > 0xffff ? "%#llx" : "%llu", (unsigned long long)v);
	} else if (c >= 0xd0 && c <= 0xd3) {
		int bytes = 1 << (c - 0xd0);
		if (mp_big(m, bytes, &v))
			return -1;
		int64_t s = (int64_t)(v << (64 - 8 * bytes)) >> (64 - 8 * bytes);
		nx2p_snprintf(b, sizeof(b), "%lld", (long long)s);
	} else if (c == 0xca || c == 0xcb) {
		if (mp_big(m, c == 0xca ? 4 : 8, &v))
			return -1;
		nx2p_snprintf(b, sizeof(b), "float bits %#llx", (unsigned long long)v);
	} else if (c >= 0xd9 && c <= 0xdb) {
		kind = 1;
		if (mp_big(m, 1 << (c - 0xd9), &n))
			return -1;
	} else if (c >= 0xc4 && c <= 0xc6) {
		kind = 2;
		if (mp_big(m, 1 << (c - 0xc4), &n))
			return -1;
	} else if (c >= 0xdc && c <= 0xdf) {
		kind = c >= 0xde ? 4 : 3;
		if (mp_big(m, c & 1 ? 4 : 2, &n))
			return -1;
	} else if ((c >= 0xd4 && c <= 0xd8) || (c >= 0xc7 && c <= 0xc9)) {
		kind = 5;
		n = c >= 0xd4 ? 1ull << (c - 0xd4) : 0;
		if (c < 0xd4 && mp_big(m, 1 << (c - 0xc7), &n))
			return -1;
		if (mp_big(m, 1, &v))
			return -1;
	} else {
		return -1;
	}
	if (!kind) {
		put(t, b);
		return 0;
	}
	if (kind == 3 || kind == 4) {
		if (n > m->n - m->p)   /* every entry has at least one byte */
			return -1;
		put(t, kind == 3 ? "[" : "{");
		for (uint64_t i = 0; i < n; i++) {
			if (i)
				put(t, ", ");
			if (mp_value(m, t, depth + 1))
				return -1;
			if (kind == 4) {
				put(t, ": ");
				if (mp_value(m, t, depth + 1))
					return -1;
			}
		}
		put(t, kind == 3 ? "]" : "}");
		return 0;
	}
	if (n > m->n - m->p)
		return -1;
	put_bytes(t, m->d + m->p, (size_t)n, kind == 1);
	m->p += (size_t)n;
	return 0;
}

/* a report is one map: a line per entry. Returns the number of entries, -1 if
 * the data is broken (what could be read has been printed). */
int nx2p_erpt_print(const uint8_t *data, size_t len, void (*line)(const char *text, void *arg), void *arg)
{
	struct mp m = { data, len, 0 };
	uint64_t n;
	if (!len)
		return -1;
	uint8_t c = m.d[m.p++];
	if (c >= 0x80 && c <= 0x8f)
		n = c & 15;
	else if (c != 0xde && c != 0xdf)
		return -1;
	else if (mp_big(&m, c == 0xde ? 2 : 4, &n))
		return -1;
	for (uint64_t i = 0; i < n; i++) {
		static char b[1000];
		struct text t = { b, sizeof(b), 0 };
		put(&t, "  ");
		int bad = mp_value(&m, &t, 0);
		put(&t, " = ");
		bad = bad || mp_value(&m, &t, 0);
		line(b, arg);
		if (bad) {
			line("  (the report's data ends or breaks here)", arg);
			return -1;
		}
	}
	return (int)n;
}

#ifdef NX2_SWITCH2
#include <kaihen.h>
#include <switch.h>

enum { SESSION_REPORT = 0, SESSION_MANAGER = 1, SESSION_ATTACHMENT = 2 };       /* erpt:r */
enum { MANAGER_LIST = 0, MANAGER_ATTACHMENTS = 6 };
enum { OBJECT_OPEN = 0, OBJECT_READ = 1, OBJECT_CLOSE = 4 };                    /* report or attachment */
#define MAX_REPORTS 50
#define ATTACHMENT_ENTRY 0x3c

typedef struct { u8 b[20]; } Id;
typedef struct {
	u32 type;
	Id id;
	u8 meta[32];
	u32 flags, pad;
	s64 time_user, time_network, size;
	u64 reserved[3];
} Report;
static struct { u32 count, pad; Report r[MAX_REPORTS]; } list;
_Static_assert(sizeof(Report) == 0x70 && sizeof(list) == 0x15e8, "layout of erpt's list");

static Service erpt, manager;

/* START/OK/FAIL around a call with a Result, in the crash channel */
#define STEP_RC(phase, call) ({ \
	struct nx2p_step s_; \
	nx2p_begin(&s_, NX2P_CRASH, PH(phase), "%s", #call); \
	Result rc_ = call; \
	(void)nx2p_end(&s_, R_SUCCEEDED(rc_), rc_, "%04u-%04u", 2000 + R_MODULE(rc_), R_DESCRIPTION(rc_)); \
	rc_; \
})

static Result open_service(void)
{
	Service ro, hen, sm;
	Handle h = INVALID_HANDLE;
	Result rc = STEP_RC("ERPT.RO", kaihenGetRoSession(&ro));
	if (R_FAILED(rc) || R_FAILED(rc = STEP_RC("ERPT.HEN", kaihenOpenHomebrewSession(&ro, &hen))))
		return rc;
	rc = STEP_RC("ERPT.SM", henGetServiceManager(&hen, &h));
	serviceClose(&hen);
	if (R_FAILED(rc))
		return rc;
	serviceCreate(&sm, h);
	SmServiceName name = smEncodeName("erpt:r");
	Handle e = INVALID_HANDLE;
	rc = STEP_RC("ERPT.GET", serviceDispatchIn(&sm, 1 /* GetServiceHandle */, name,
						   .out_handle_attrs = { SfOutHandleAttr_HipcMove }, .out_handles = &e));
	/* the session belongs to kaiHEN: the handle is closed, no Close command is sent */
	svcCloseHandle(h);
	if (R_FAILED(rc))
		return rc;
	serviceCreate(&erpt, e);
	rc = STEP_RC("ERPT.MANAGER", serviceDispatch(&erpt, SESSION_MANAGER, .out_num_objects = 1, .out_objects = &manager));
	if (R_FAILED(rc))
		serviceClose(&erpt);
	return rc;
}

static void hex(const Id *id, char out[41])
{
	for (int i = 0; i < 20; i++)
		nx2p_snprintf(out + 2 * i, 3, "%02x", id->b[i]);
}

/* one report or attachment into a file; its first bytes also into keep */
static Result copy_object(u32 open_command, const Id *id, const char *path, u8 *keep, size_t keep_size, size_t *kept, u64 *total)
{
	static u8 buf[0x4000];
	Service o = { 0 };
	struct plat_file f = { 0 };
	*total = 0;
	if (kept)
		*kept = 0;
	Result rc = serviceDispatch(&erpt, open_command, .out_num_objects = 1, .out_objects = &o);
	if (R_FAILED(rc))
		return rc;
	rc = serviceDispatchIn(&o, OBJECT_OPEN, *id);
	if (R_SUCCEEDED(rc)) {
		rc = plat_open(&f, path);
		while (R_SUCCEEDED(rc) && *total < (64u << 20)) {
			u32 got = 0;
			rc = serviceDispatchOut(&o, OBJECT_READ, got, .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
						.buffers = { { buf, sizeof(buf) } });
			if (R_FAILED(rc) || !got || got > sizeof(buf))
				break;
			if (kept && *kept < keep_size) {
				size_t n = keep_size - *kept < got ? keep_size - *kept : got;
				memcpy(keep + *kept, buf, n);
				*kept += n;
			}
			rc = plat_write(&f, *total, buf, got, 0);
			*total += got;
			nx2p_beat();
		}
		if (f.open) {
			Result frc = plat_flush(&f);
			if (R_SUCCEEDED(rc))
				rc = frc;
			plat_close(&f);
		}
		serviceDispatch(&o, OBJECT_CLOSE);
	}
	serviceClose(&o);
	return rc;
}

static void copy_report(const Report *r, const char *into, void (*line)(const char *text, void *arg), void *arg)
{
	static u8 text[0x20000], raw[0x1000];
	char id[41], dir[360], path[420], b[300];
	struct nx2p_step s;
	size_t kept = 0;
	u64 total = 0;
	hex(&r->id, id);
	nx2p_snprintf(dir, sizeof(dir), "%s/erpt-%.12s", into, id);
	nx2p_begin(&s, NX2P_CRASH, PH("ERPT.COPY"), "report %s, %lld bytes listed, console clock %lld", id, (long long)r->size, (long long)r->time_user);
	Result rc = plat_mkdir(dir);
	nx2p_snprintf(path, sizeof(path), "%s/report.msgpack", dir);
	if (R_SUCCEEDED(rc))
		rc = copy_object(SESSION_REPORT, &r->id, path, text, sizeof(text), &kept, &total);
	(void)nx2p_end(&s, R_SUCCEEDED(rc), rc, "%llu bytes to %s", (unsigned long long)total, path);
	nx2p_snprintf(b, sizeof(b), "Horizon's error report %s (type %u, flags %#x, console clock %lld, %llu bytes):", id, r->type, r->flags,
		      (long long)r->time_user, (unsigned long long)total);
	line(b, arg);
	int entries = kept ? nx2p_erpt_print(text, kept, line, arg) : -1;
	nx2p_log(NX2P_CRASH, NX2P_K, PH("ERPT.COPY"), entries < 0 ? "WARN" : "INFO", "%d entries%s", entries,
		 total > kept ? ", only the first 128 KiB as text" : "");
	/* attachments: dumps and system logs, for the PC */
	u32 count = 0;
	memset(raw, 0, sizeof(raw));
	rc = serviceDispatchInOut(&manager, MANAGER_ATTACHMENTS, r->id, count, .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
				  .buffers = { { raw, sizeof(raw) } });
	nx2p_log(NX2P_CRASH, NX2P_K, PH("ERPT.ATTACH"), R_SUCCEEDED(rc) ? "INFO" : "FAIL", "%u attachments (%#x)", count, rc);
	for (u32 i = 0; R_SUCCEEDED(rc) && i < count && i < sizeof(raw) / ATTACHMENT_ENTRY; i++) {
		Id aid;
		char name[33];
		memcpy(&aid, raw + i * ATTACHMENT_ENTRY, sizeof(aid));
		memcpy(name, raw + i * ATTACHMENT_ENTRY + 28, 32);
		name[32] = 0;
		for (char *c = name; *c; c++)
			if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c == '.' || *c == '-'))
				*c = '_';
		nx2p_snprintf(path, sizeof(path), "%s/att%u-%s", dir, i, name[0] ? name : "bin");
		Result arc = copy_object(SESSION_ATTACHMENT, &aid, path, NULL, 0, NULL, &total);
		nx2p_log(NX2P_CRASH, NX2P_K, PH("ERPT.ATTACH"), R_SUCCEEDED(arc) ? "OK" : "FAIL", "%s: %llu bytes (%#x)", path, (unsigned long long)total, arc);
	}
}

int nx2p_erpt_collect(const char *into, void (*line)(const char *text, void *arg), void *arg)
{
	static char known[MAX_REPORTS * 42 * 4 + 1], now[MAX_REPORTS * 42 + 1];
	static const char path[] = NX2P_DIAG_ROOT "/erpt-known.txt";
	size_t got = 0, n = 0;
	int copied = 0;
	Result rc = open_service();
	if (R_FAILED(rc))
		return -1;
	u32 filter = 2;   /* reports of every kind */
	memset(&list, 0, sizeof(list));
	rc = STEP_RC("ERPT.LIST", serviceDispatchIn(&manager, MANAGER_LIST, filter, .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
						    .buffers = { { &list, sizeof(list) } }));
	if (R_SUCCEEDED(rc)) {
		int first_time = plat_read(path, 0, known, sizeof(known) - 1, &got) != 0;
		known[got] = 0;
		if (list.count > MAX_REPORTS)
			list.count = MAX_REPORTS;
		for (u32 i = 0; i < list.count; i++) {
			char id[41];
			hex(&list.r[i].id, id);
			if (!first_time && into && !strstr(known, id)) {
				copy_report(&list.r[i], into, line, arg);
				copied++;
			}
			n += (size_t)nx2p_snprintf(now + n, sizeof(now) - n, "%s\n", id);
		}
		struct plat_file f = { 0 };
		Result wrc = plat_open(&f, path);
		if (R_SUCCEEDED(wrc))
			wrc = plat_write(&f, 0, now, n, 1);
		plat_close(&f);
		nx2p_log(NX2P_CRASH, NX2P_K, PH("ERPT.LIST"), R_SUCCEEDED(wrc) ? "INFO" : "FAIL", "%u reports on the console, %d new ones copied%s (%#x)",
			 list.count, copied, first_time ? ", first look: only noted which there are" : "", wrc);
	}
	serviceClose(&manager);
	serviceClose(&erpt);
	return R_SUCCEEDED(rc) ? copied : -1;
}
#else
int nx2p_erpt_collect(const char *into, void (*line)(const char *text, void *arg), void *arg)
{
	(void)into;
	(void)line;
	(void)arg;
	nx2p_log(NX2P_CRASH, NX2P_K, PH("ERPT"), "SKIP", "error reports exist on the console only");
	return 0;
}
#endif
