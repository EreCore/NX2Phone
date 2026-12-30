/* SPDX-License-Identifier: GPL-2.0-or-later
 * Verify sizes and streaming digests of files listed in manifest.sha256.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "env_manifest.h"
#include "env_sha256.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define MANIFEST "manifest.sha256"

static int parse(char *line, char **name, uint64_t *size)
{
	for (int i = 0; i < 64; i++) {
		char c = line[i];
		if (c >= 'A' && c <= 'F')
			c = line[i] = (char)(c + 'a' - 'A');
		if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f'))
			return EINVAL;
	}
	if (strncmp(line + 64, "  ", 2))
		return EINVAL;
	line[64] = 0;
	char *p = line + 66;
	if (*p < '0' || *p > '9')
		return EINVAL;
	*size = 0;
	while (*p >= '0' && *p <= '9') {
		unsigned digit = *p++ - '0';
		if (*size > (UINT64_MAX - digit) / 10)
			return ERANGE;
		*size = *size * 10 + digit;
	}
	if (strncmp(p, "  ", 2))
		return EINVAL;
	p += 2;
	/* The manifest names siblings only. A device prefix would escape the card directory. */
	if (!*p || !strcmp(p, ".") || !strcmp(p, "..") || strpbrk(p, "/\\:"))
		return EINVAL;
	for (char *q = p; *q; q++)
		if ((unsigned char)*q < 32)
			return EINVAL;
	*name = p;
	return 0;
}

static int verify(const char *path, uint64_t size, const char *expected, int (*poll)(void), const char **status)
{
	struct stat st;
	if (stat(path, &st)) {
		int rc = errno;
		if (rc == ENOENT)
			*status = "missing";
		return rc;
	}
	if (!S_ISREG(st.st_mode))
		return EINVAL;
	if ((uint64_t)st.st_size != size) {
		*status = "size";
		return EBADMSG;
	}
	FILE *f = fopen(path, "rb");
	if (!f) {
		int rc = errno;
		if (rc == ENOENT)
			*status = "missing";
		return rc;
	}
	static unsigned char buffer[65536];   /* one serial reader, independent of the NRO stack size */
	struct env_sha256 sha;
	env_sha256_init(&sha);
	int rc = 0;
	for (;;) {
		if (poll()) {
			rc = ECANCELED;
			break;
		}
		size_t n = fread(buffer, 1, sizeof(buffer), f);
		if (ferror(f)) {
			rc = errno ? errno : EIO;
			break;
		}
		env_sha256_update(&sha, buffer, n);
		if (n < sizeof(buffer))
			break;
	}
	if (fclose(f))
		return errno;
	if (rc)
		return rc;
	if (sha.bytes != size) {
		*status = "size";
		return EBADMSG;
	}
	char hash[65];
	env_sha256_final(&sha, hash);
	if (strcmp(hash, expected)) {
		*status = "hash";
		return EBADMSG;
	}
	*status = "ok";
	return 0;
}

int env_check_manifest(const char *executable, int (*poll)(void), env_report_fn report)
{
	char path[4096], line[1024];
	if (!executable || !*executable)
		return EINVAL;
	const char *slash = strrchr(executable, '/');
	size_t dir = slash ? (size_t)(slash + 1 - executable) : 0;
	if (dir + sizeof(MANIFEST) > sizeof(path))
		return ENAMETOOLONG;
	memcpy(path, executable, dir);
	memcpy(path + dir, MANIFEST, sizeof(MANIFEST));
	FILE *f = fopen(path, "rb");
	if (!f)
		return errno;
	unsigned nr = 0;
	int first = 0;
	for (;;) {
		if (poll()) {
			first = ECANCELED;
			break;
		}
		size_t n = 0;
		int c, rc = 0;
		while ((c = fgetc(f)) != EOF && c != '\n') {
			if (!c)
				rc = EINVAL;
			if (n + 1 == sizeof(line)) {
				rc = EOVERFLOW;
				/* Drain the rest so a malformed line cannot hide later files. */
				if (poll()) {
					rc = ECANCELED;
					break;
				}
				continue;
			}
			line[n++] = (char)c;
		}
		if (ferror(f)) {
			first = errno ? errno : EIO;
			report(nr + 1, MANIFEST, NULL, first);
			break;
		}
		if (!n && c == EOF)
			break;
		if (n && line[n - 1] == '\r')
			n--;
		line[n] = 0;
		nr++;
		char *name = NULL;
		const char *status = NULL;
		uint64_t size;
		if (!rc)
			rc = parse(line, &name, &size);
		if (!rc && dir + strlen(name) >= sizeof(path))
			rc = ENAMETOOLONG;
		if (!rc) {
			memcpy(path + dir, name, strlen(name) + 1);
			rc = verify(path, size, line, poll, &status);
		}
		report(nr, name ? name : MANIFEST, status, rc);
		if (rc && !first)
			first = rc;
		if (rc == ECANCELED)
			break;
	}
	if (fclose(f)) {
		int rc = errno;
		report(nr, MANIFEST, NULL, rc);
		return rc;
	}
	return !nr && !first ? EINVAL : first;
}
