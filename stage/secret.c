/* SPDX-License-Identifier: GPL-2.0-or-later
 * What nobody else may read is taken out of a line (secret.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "secret.h"

#include <stddef.h>
#include <string.h>

static const char HIDDEN[] = "<hidden>", ADDRESS[] = "<mail>";

static int digit(char c) { return c >= '0' && c <= '9'; }
static int letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int word(char c) { return letter(c) || digit(c) || c == '_'; }
static int in_key(char c) { return word(c) || (c && strchr(".~+/=%-", c)); }

static size_t run(const char *s, int (*is)(char))
{
	size_t n = 0;
	while (s[n] && is(s[n]))
		n++;
	return n;
}

/* Letters and digits mixed, and not the name of an object: "token=android.os.BinderProxy@18bfaa2" says who it was */
static int random_looking(const char *s, size_t n)
{
	int digits = 0, letters = 0;
	for (size_t i = 0; i < n; i++) {
		digits += digit(s[i]);
		letters += letter(s[i]);
	}
	return n >= 16 && digits > 1 && letters > 1 && s[n] != '@' && strncmp(s, "android.", 8) && strncmp(s, "com.", 4);
}

/* A key that shows by itself what it is: Google's, and signed ones in general */
static size_t known_key(const char *s)
{
	static const char *const begins[] = { "aas_et/", "ya29.", "oauth2_4/", "1//0", "4/0A", "eyJ" };
	for (size_t i = 0; i < sizeof(begins) / sizeof(begins[0]); i++)
		if (!strncmp(s, begins[i], strlen(begins[i]))) {
			const size_t n = run(s, in_key);
			return n >= 20 ? n : 0;
		}
	return 0;
}

static int ends_with(const char *s, size_t n, const char *end)
{
	const size_t l = strlen(end);
	if (n < l)
		return 0;
	for (size_t i = 0; i < l; i++)
		if ((s[n - l + i] | 0x20) != end[i])
			return 0;
	return 1;
}

/* s[at] is '=' or ':'. The secret behind the name before it: where it begins, and how long it is */
static size_t named_key(const char *s, size_t at, size_t *begin)
{
	static const char *const names[] = { "token", "auth", "sid", "secret", "cookie", "authorization", "session", "androidid" };
	size_t end = at, b = at + 1;
	while (end && (s[end - 1] == '"' || s[end - 1] == ' '))         /* "name" : "value" */
		end--;
	size_t from = end;
	while (from && word(s[from - 1]))
		from--;
	const int password = ends_with(s + from, end - from, "password") || ends_with(s + from, end - from, "passwd");
	int is = password;
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]) && !is; i++)
		is = ends_with(s + from, end - from, names[i]);
	if (!is)
		return 0;
	while (s[b] == ' ' || s[b] == '"' || s[b] == '\'')
		b++;
	if (!strncmp(s + b, "Bearer ", 7) || !strncmp(s + b, "OAuth ", 6) || !strncmp(s + b, "Basic ", 6))
		b += strcspn(s + b, " ") + 1;
	*begin = b;
	if (password)
		return strcspn(s + b, " &;,\"'");
	const size_t n = run(s + b, in_key);
	return random_looking(s + b, n) ? n : 0;
}

/* s[at] is '@', or "%40" in a form. How many characters of a mail address are before it and from there on, or 0 */
static size_t address(const char *s, size_t at, size_t *before)
{
	const size_t sign = s[at] == '@' ? 1 : 3;
	static const char *const files[] = { "so", "jar", "apk", "dex", "odex", "vdex", "oat", "art", "java" };
	size_t from = at, n = 0, last = 0;
	while (from && (word(s[from - 1]) || strchr(".%+-", s[from - 1])))
		from--;
	if (from && (s[from - 1] == '@' || !strncmp(s + from, "data@", 5) || !strncmp(s + from, "system@", 7)))
		return 0;               /* a path in one name: "data@app@com.example.app@idmap" */
	const char *d = s + at + sign;
	for (; word(d[n]) || d[n] == '-' || (d[n] == '.' && n && word(d[n + 1])); n++)
		if (d[n] == '.')
			last = n + 1;
	const char *end = d + last;
	const size_t l = n - last;
	if (from == at || !last || l < 2 || run(end, letter) != l)      /* "composer@2.4", "BinderProxy@18bfaa2" */
		return 0;
	for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)   /* "system@framework@boot.art" */
		if (strlen(files[i]) == l && !strncmp(end, files[i], l))
			return 0;
	*before = at - from;
	return n + sign;
}

void secret_hide(char *line)
{
	size_t to = 0;                  /* what is written never gets ahead of what is read */
	for (size_t i = 0; line[i];) {
		size_t begin = i, n = 0, before = 0;
		if (!i || !word(line[i - 1]))
			n = known_key(line + i);
		if (!n && (line[i] == '=' || line[i] == ':'))
			n = named_key(line, i, &begin);
		if (n >= sizeof(HIDDEN) - 1 || (n && begin > i)) {
			memmove(line + to, line + i, begin - i);
			to += begin - i;
			const size_t l = n < sizeof(HIDDEN) - 1 ? n : sizeof(HIDDEN) - 1;       /* a short password: as many signs */
			memcpy(line + to, l < sizeof(HIDDEN) - 1 ? "********" : HIDDEN, l);
			to += l;
			i = begin + n;
			continue;
		}
		if ((line[i] == '@' || !strncmp(line + i, "%40", 3)) && (n = address(line, i, &before)) != 0 && before <= to) {
			to -= before;
			memcpy(line + to, ADDRESS, sizeof(ADDRESS) - 1);
			to += sizeof(ADDRESS) - 1;
			i += n;
			continue;
		}
		line[to++] = line[i++];
	}
	line[to] = 0;
}
