/* SPDX-License-Identifier: GPL-2.0-or-later
 * Apps without the shell that Zygote starts them with (wrapped.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "wrapped.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <lkl.h>
#include <lkl_host.h>

#define SHELL "/system/bin/sh"
#define WRAPPER "/system/bin/app_process32"

/* The words of a command in which only '...' has a meaning, as Zygote writes it
 * (appendQuotedShellArgs). The words lie in out, *n is how many. 0, or -1: the
 * shell may understand it in another way than we do. */
static int split(const char *c, char *out, char **word, int most, int *n)
{
	*n = 0;
	for (;;) {
		while (*c == ' ')
			c++;
		if (!*c)
			return 0;
		if (*n == most)
			return -1;
		word[(*n)++] = out;
		for (int quoted = 0; *c && (quoted || *c != ' '); c++) {
			if (*c == '\'') {
				quoted = !quoted;
				if (quoted && !strchr(c + 1, '\''))
					return -1;
			} else if (!quoted && c[0] == '\\' && c[1] == '\'') {
				*out++ = *++c;          /* a quotation mark between two quoted parts */
			} else if (!quoted && strchr("\\\"$`;&|<>()*?[]{}~#!=\t\n", *c) && !(*c == '=' && *n > 1)) {
				return -1;
			} else {
				*out++ = *c;
			}
		}
		*out++ = 0;
	}
}

char **nx2_wrapped_args(const char *path, char *const *argv)
{
	if (strcmp(path, SHELL) || !argv[0] || !argv[1] || strcmp(argv[1], "-c") || !argv[2] || argv[3] ||
	    strncmp(argv[2], WRAPPER " /", sizeof(WRAPPER) + 1))
		return NULL;
	enum { WORDS = 256 };
	int n;
	char **w = malloc((WORDS + 1) * sizeof(*w) + strlen(argv[2]) + 2);
	if (!w)
		return NULL;
	if (split(argv[2], (char *)(w + WORDS + 1), w, WORDS, &n) || n < 2) {
		free(w);
		return NULL;
	}
	w[n] = NULL;
	for (int i = 2; i + 1 < n; i++) {
		if (strcmp(w[i], "com.android.internal.os.WrapperInit"))
			continue;
		/* Zygote waits at this descriptor for the number of the process, as DataInputStream.readInt()
		 * takes it. "0": it has it. If it does not get there, WrapperInit tries again itself. */
		static char none[] = "0";
		const int fd = atoi(w[i + 1]);
		uint32_t pid = __builtin_bswap32((uint32_t)lkl_sys_getpid());
		if (fd > 0 && lkl_sys_write((unsigned)fd, (char *)&pid, sizeof(pid)) == sizeof(pid)) {
			lkl_sys_close((unsigned)fd);
			w[i + 1] = none;
		}
		break;
	}
	memmove(w, w + 1, (size_t)n * sizeof(*w));     /* without the wrapper */
	return w;
}

/* Does the name begin with one of these words? */
static int one_of(const char *name, const char *const *words)
{
	for (; *words; words++)
		if (!strncmp(name, *words, strlen(*words)))
			return 1;
	return 0;
}

static const char *stacks_for(const char *path, char *const *argv)
{
	/* Java programs that come with the system, and three that only sound like it */
	static const char *const own[] = { "system_server", "com.android.", "android.", "org.lineageos.", "nx2phone.", NULL };
	static const char *const others[] = { "com.android.chrome", "com.android.vending", "com.android.webview", NULL };
	/* decoders put large tables on their stacks, and dex2oat goes deep into a program */
	static const char *const deep[] = { "media", "audioserver", "dex2oat", NULL };
	const char *base = strrchr(path, '/');
	base = base ? base + 1 : path;
	if (strncmp(path, "/system/", 8) && strncmp(path, "/vendor/", 8) && strncmp(path, "/apex/", 6) && strncmp(path, "/system_ext/", 12))
		return "0,0";
	if (!strcmp(base, "app_process64"))
		for (int i = 0; argv[i]; i++)
			if (!strncmp(argv[i], "--nice-name=", 12))
				return one_of(argv[i] + 12, own) && !one_of(argv[i] + 12, others) ? "256,512" : "0,0";
	return one_of(base, deep) ? "0,0" : "256,512";
}

char **nx2_stacks_env(const char *path, char *const *argv, char **envp)
{
	const char *want = stacks_for(path, argv);
	int n = 0, at = -1;
	for (; envp[n]; n++)
		if (!strncmp(envp[n], "NX2_STACKS=", 11))
			at = n;
	if (at >= 0 && !strcmp(envp[at] + 11, want))
		return envp;
	enum { TEXT = 24 };
	char **out = malloc((size_t)(n + 2) * sizeof(*out) + TEXT);
	if (!out)
		return envp;
	memcpy(out, envp, (size_t)n * sizeof(*out));
	char *s = (char *)(out + n + 2);
	snprintf(s, TEXT, "NX2_STACKS=%s", want);
	if (at < 0)
		at = n++;
	out[at] = s;
	out[n] = NULL;
	return out;
}
