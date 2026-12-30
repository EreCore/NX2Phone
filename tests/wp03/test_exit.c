/* SPDX-License-Identifier: GPL-2.0-or-later
 * Request exit while each measurement owns resources and verify complete cleanup.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "app.h"
#include "nx2host.h"
#include "probe.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

enum trigger { LOW, MANY, THREADS, APPEND, STREAM };
static enum trigger target;
static struct nx2h_stats before;
static char latency[4096], stream[4096];
static int requested, error;

static int reached(const char *path, off_t size)
{
	struct stat st;
	if (stat(path, &st) == 0)
		return st.st_size >= size;
	if (errno != ENOENT)
		error = errno;
	return 0;
}

/* The production simulator's environment variable requests exit before
 * the first probe. This test injects the same event at a known live count. */
int nx2p_app_exit_wanted(void)
{
	if (requested || error)
		return 1;
	struct nx2h_stats st;
	nx2h_stats(&st);
	switch (target) {
	case LOW:
		requested = st.mem_used >= before.mem_used + (64u << 20);
		break;
	case MANY:
		requested = st.image_maps >= 70;
		break;
	case THREADS:
		requested = st.threads >= 12;
		break;
	case APPEND:
		requested = reached(latency, 4096);
		break;
	case STREAM:
		requested = reached(stream, 2u << 20);
		break;
	}
	return requested || error;
}

static int gone(const char *path)
{
	struct stat st;
	return stat(path, &st) < 0 && errno == ENOENT;
}

static int cancel(const struct nx2p_probe *p, enum trigger when)
{
	target = when;
	requested = 0;
	error = 0;
	nx2h_stats(&before);
	int rc = p->run();
	struct nx2h_stats after;
	nx2h_stats(&after);
	if (rc != -1 || !requested || error || !gone(latency) || !gone(stream) ||
	    after.threads != before.threads || after.image_maps != before.image_maps ||
	    after.mem_used != before.mem_used || after.mem_free != before.mem_free || after.sysres_used != before.sysres_used) {
		fprintf(stderr, "%s trigger=%d rc=%d requested=%d errno=%d threads=%d images=%d used=%llu sysres=%llu\n",
			p->id, when, rc, requested, error, after.threads, after.image_maps,
			(unsigned long long)after.mem_used, (unsigned long long)after.sysres_used);
		return 1;
	}
	return 0;
}

static int make_path(char *out, size_t size, const char *name)
{
	int n = snprintf(out, size, "%s/%s", nx2p_log_dir(), name);
	return n < 0 || (size_t)n >= size;
}

int main(int argc, char **argv)
{
	if (argc != 2)
		return 2;
	const struct nx2p_log_options log = { .root = argv[1], .stage = "S0" };
	if (nx2p_log_open(&log))
		return 2;
	int rc = nx2h_init();
	int bad = rc || make_path(latency, sizeof(latency), "wp03-latency.bin") ||
		  make_path(stream, sizeof(stream), "wp03-stream.bin");
	if (!bad) {
		bad |= cancel(&nx2p_probes_memory[0], LOW);
		bad |= cancel(&nx2p_probes_memory[1], MANY);
		bad |= cancel(&nx2p_probes_thread[0], THREADS);
		bad |= cancel(&nx2p_probes_card[0], APPEND);
		bad |= cancel(&nx2p_probes_card[0], STREAM);
	}
	if (!rc)
		bad |= nx2h_fini() != 0;
	nx2p_log_close("exit test complete");
	return bad;
}
