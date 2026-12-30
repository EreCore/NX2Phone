/* SPDX-License-Identifier: GPL-2.0-or-later
 * The phone's way into the internet (net.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "net.h"

#include "nx2host.h"
#include "nx2hw.h"
#include "nx2kernel.h"
#include "nx2p_log.h"
#include "control.h"
#include "stage.h"

#define PH(x) NX2P_STAGE "." x
#define SOON_NS 1000000000ULL           /* no network yet: look again */
#define AGAIN_NS 15000000000ULL         /* ask the console for one again, or for the sockets */
#define QUICK_NS 3000000000ULL          /* the same while somebody may be waiting for it: after sleep mode */
#define PATIENT_NS 90000000000ULL       /* so long */
#define PULL_NS 3000000000ULL           /* gone for so long: the phone sees its cable pulled out */
#define HINT_NS 20000000000ULL          /* and so long: somebody has to help */
#define LOOK_NS 5000000000ULL           /* is it still the same network? */
#define RESOLVER_NS 300000000000ULL      /* the console may have changed to another one, with other resolvers */

static uint64_t next, ask, resolvers;
static uint32_t address;                /* of the console, 0: offline */
static int asked;

/* The console leaves its network in sleep mode. The phone did not hear of it: it asked names into nowhere, and its
 * programs waited for connections that were long gone (run 0049). */
static uint64_t lost;                   /* since when, 0: it has one */
static int pulled, hinted;

static void without(uint64_t now)
{
	if (!lost) {
		lost = now;
		if (address)
			nx2p_log(NX2P_RUNTIME, NX2P_N, PH("NET"), "INFO", "the console has lost its network");
	}
	if (!pulled && nx2k_net_up() && now - lost >= PULL_NS) {
		pulled = 1;
		(void)nx2k_net_cable(0);
	}
	if (!hinted && now - lost >= HINT_NS) {
		hinted = 1;
		control_network(0);
	}
}

static void back(uint64_t now)
{
	if (lost && (pulled || hinted))
		nx2p_log(NX2P_RUNTIME, NX2P_N, PH("NET"), "INFO", "the console has its network again after %u s",
			 (unsigned)((now - lost) / 1000000000ULL));
	lost = 0;
	if (hinted)
		control_network(1);
	hinted = 0;
	if (pulled && !nx2k_net_cable(1))
		pulled = 0;
}

/* The console's clock may be months behind: without Nintendo's servers nobody
 * sets it. No certificate is valid then, and for Android that is a network
 * without internet (run 0047). So the time comes before the network does. */
static nx2h_thread_t clock_thread;
static int clock_started;
static _Atomic int clock_done, clock_stop;

static void clock_main(void *arg)
{
	(void)arg;
	/* Cloudflare and Google by address: the resolvers may not work, or know only some names */
	static const char *const servers[] = { "162.159.200.1", "216.239.35.0", "162.159.200.123", "216.239.35.4" };
	uint32_t dns, dns2;
	int64_t by = 0;
	int rc = nx2h_net_init(&dns, &dns2);
	for (unsigned i = 0; !rc && i < sizeof(servers) / sizeof(*servers) && !clock_stop; i++) {
		rc = nx2k_time_sync(servers[i], &by);
		if (!rc)
			break;
		rc = i + 1 == sizeof(servers) / sizeof(*servers) ? rc : 0;
	}
	if (rc) {      /* Android asks as well, later on */
		nx2p_log(NX2P_RUNTIME, NX2P_N, PH("CLOCK"), "WARN", "nobody told the time, the console's clock counts");
	} else if (!clock_stop) {
		nx2p_log(NX2P_RUNTIME, NX2P_N, PH("CLOCK"), "INFO", "the time comes from the internet, %+.1f s from the clock before",
			 (double)by / 1e9);
		nx2h_clock_save((uint64_t)(nx2k_wall_ns() / 1000000000LL));    /* for the next start, also without a network */
	}
	clock_done = 1;
}

static int clock_ready(void)
{
	if (!clock_started && !clock_done) {
		clock_started = !nx2h_thread_create(&clock_thread, clock_main, NULL, NULL, 131072, -1);
		if (!clock_started)
			clock_done = 1;
	}
	return clock_done;
}

void net_poll(uint64_t now)
{
	if (now < next)
		return;
	if (!asked)        /* the game may not need a network, and then the console leaves its Wi-Fi off */
		nx2h_net_keepalive_start();
	const uint32_t is = nx2h_net_address();
	if (!is) {
		/* Sleep mode, flight mode, or it is still looking. The phone gets its network when the console has one:
		 * Android waits longer after each time that a network leads nowhere, in the end for minutes. */
		if (!asked)
			nx2p_log(NX2P_RUNTIME, NX2P_N, PH("NET"), "INFO", "the console has no network yet");
		else if (now >= ask && nx2h_net_keepalive_poll())
			ask = now + (lost && now - lost < PATIENT_NS ? QUICK_NS : AGAIN_NS);
		without(now);
		asked = 1;
		address = 0;
		next = now + SOON_NS;
		return;
	}
	asked = 1;
	static uint32_t known;      /* address is set only when the clock is right as well */
	if (is != known)
		nx2h_net_remember();
	known = is;
	if (!nx2k_net_up()) {
		if (!clock_ready())
			return;
		const int rc = nx2k_net_card();
		nx2p_log(NX2P_RUNTIME, NX2P_N, PH("NET"), rc ? "WARN" : "INFO",
			 rc ? "no sockets, status %d" : "the phone has a network, status %d", rc);
		next = now + (rc ? AGAIN_NS : LOOK_NS);
		resolvers = now + RESOLVER_NS;
	} else {
		/* Somebody may have carried it to another network: then others know the names */
		if (is != address || now >= resolvers) {
			nx2k_net_refresh_dns();
			resolvers = now + RESOLVER_NS;
		}
		next = now + LOOK_NS;
	}
	back(now);
	address = is;
}

void net_end(void)
{
	clock_stop = 1;
	if (clock_started)
		nx2h_thread_join(clock_thread);
	clock_started = 0;
}
