/* SPDX-License-Identifier: GPL-2.0-or-later
 * Takes secrets and personal parts out of a line of text (from NX2PC,
 * diag/src/nx2diag.c, unchanged). */
#include "nx2diag.h"

#include <stdio.h>
#include <string.h>

/* ASCII character classes without the C library's ctype/locale functions:
 * the crash report runs in a fault handler, where the thread pointer can
 * still be the guest program's, so the runtime's thread-local locale tables
 * behind a_alpha() & co. are out of reach (sandbox: a guest fault became a
 * second fault inside the report, and no crash file was written). */
static int a_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int a_digit(int c) { return c >= '0' && c <= '9'; }
static int a_alnum(int c) { return a_alpha(c) || a_digit(c); }
static int a_lower(int c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }
static int a_ncaseeq(const char *s, const char *lower_word, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (a_lower((unsigned char)s[i]) != lower_word[i])
			return 0;
	return 1;
}

static int key_is_secret(const char *k, size_t n)
{
	static const char *const keys[] = {
		"password", "passwd", "pass", "pwd", "token", "secret", "auth",
		"authorization", "cookie", "session_key", "key", "psk", "bearer",
		"credential", "pin", "otp", "sid",
	};
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		size_t kl = strlen(keys[i]);
		if (n < kl)
			continue;
		/* key ends with the secret word: "access_token", "X-Auth" ... */
		const char *tailp = k + n - kl;
		size_t j = 0;
		while (j < kl && a_lower((unsigned char)tailp[j]) == keys[i][j])
			j++;
		if (j == kl && (n == kl || !a_alnum((unsigned char)tailp[-1]) ||
				!strcmp(keys[i], "token") || !strcmp(keys[i], "secret")))
			return 1;
	}
	return 0;
}

char *nx2diag_sanitize(const char *in, char *out, size_t out_size)
{
	size_t o = 0;
	if (!out_size)
		return out;
	if (!in)
		in = "(null)";
#define PUT(ch) do { if (o + 1 < out_size) out[o++] = (ch); } while (0)
#define PUTS(s) do { for (const char *q_ = (s); *q_; q_++) PUT(*q_); } while (0)
	for (size_t i = 0; in[i];) {
		unsigned char c = (unsigned char)in[i];
		/* key=value / key: value / "key":"value" with a secret key */
		if (a_alpha(c) && (i == 0 || !a_alnum((unsigned char)in[i - 1]))) {
			size_t k = i;
			while (a_alnum((unsigned char)in[k]) || in[k] == '_' || in[k] == '-')
				k++;
			size_t v = k;
			if (in[v] == '"')
				v++;
			if ((in[v] == '=' || in[v] == ':') && key_is_secret(in + i, k - i)) {
				for (size_t j = i; j <= v; j++)
					PUT(in[j]);
				v++;
				while (in[v] == ' ' || in[v] == '"')
					v++;
				/* "Authorization: Bearer xyz": the scheme word goes too */
				if (a_ncaseeq(in + v, "bearer ", 7) || a_ncaseeq(in + v, "basic ", 6) ||
				    a_ncaseeq(in + v, "digest ", 7)) {
					while (in[v] && in[v] != ' ')
						v++;
					v++;
				}
				while (in[v] && in[v] != '&' && in[v] != ';' && in[v] != ',' &&
				       in[v] != '"' && in[v] != '\n' && in[v] != ' ')
					v++;
				PUTS("***");
				i = v;
				continue;
			}
		}
		/* URLs: keep scheme, host and path, drop query and fragment */
		if (c == '?' || c == '#') {
			const char *s = in + i;
			int in_url = 0;
			for (const char *b = s; b > in && b[-1] != ' '; b--)
				if (b - in >= 3 && !strncmp(b - 3, "://", 3)) {
					in_url = 1;
					break;
				}
			if (in_url) {
				PUTS("?…");
				while (in[i] && in[i] != ' ' && in[i] != '"' && in[i] != '\n')
					i++;
				continue;
			}
		}
		/* Personal files: /home/<user>/<not hidden>... -> /home/<user>/<…> */
		if (c == '/' && !strncmp(in + i, "/home/", 6)) {
			size_t u = i + 6;
			while (in[u] && in[u] != '/' && in[u] != ' ')
				u++;
			if (in[u] == '/' && in[u + 1] && in[u + 1] != '.' && in[u + 1] != ' ') {
				for (size_t j = i; j <= u; j++)
					PUT(in[j]);
				PUTS("<…>");
				i = u + 1;
				while (in[i] && in[i] != ' ' && in[i] != '"' && in[i] != '\n')
					i++;
				continue;
			}
		}
		/* Long opaque blobs (tokens, keys): 32+ chars of base64/hex alphabet
		 * with both letters and digits. */
		if (a_alnum(c) && (i == 0 || !a_alnum((unsigned char)in[i - 1]))) {
			size_t e = i;
			int digits = 0, alpha = 0;
			while (a_alnum((unsigned char)in[e]) || in[e] == '+' || in[e] == '/' ||
			       in[e] == '_' || in[e] == '-' || (in[e] == '=' && (in[e + 1] == '=' || !a_alnum((unsigned char)in[e + 1])))) {
				digits |= a_digit((unsigned char)in[e]) != 0;
				alpha |= a_alpha((unsigned char)in[e]) != 0;
				e++;
			}
			if (e - i >= 32 && digits && alpha) {
				int slash = 0;
				for (size_t j = i; j < e; j++)
					slash |= in[j] == '/';
				if (!slash) {   /* paths are not blobs */
					char tmp[32];
					snprintf(tmp, sizeof(tmp), "<blob:%zu>", e - i);
					PUTS(tmp);
					i = e;
					continue;
				}
			}
		}
		if (c == '\t')
			PUT(' ');
		else if (c < 0x20 || c == 0x7f)
			PUT('?');
		else
			PUT((char)c);
		i++;
	}
	out[o] = 0;
	return out;
#undef PUT
#undef PUTS
}
