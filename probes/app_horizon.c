/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone test programs on the Switch 2.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * The game must not be closed from the HOME menu while images are mapped or
 * the GPU works: NX2PC froze the console's next start that way (its session
 * 47). appletLockExit() makes the system wait up to 15 s; a thread of its own
 * looks after the messages, because the main thread measures.
 */
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "app.h"
#include "nx2p_log.h"

#define PH(x) NX2P_STAGE "." x

static Thread pump;
static int pump_on, locked, screen_on;
static volatile int pump_stop, exit_wanted;
static Mutex screen_lock;
static PadState pad;
static AppletHookCookie cookie;

static void on_event(AppletHookType hook, void *arg)
{
	(void)arg;
	if (hook == AppletHookType_OnExitRequest)
		__atomic_store_n(&exit_wanted, 1, __ATOMIC_RELEASE);
}

static void pump_main(void *arg)
{
	(void)arg;
	nx2p_thread_name("applet");
	while (!__atomic_load_n(&pump_stop, __ATOMIC_ACQUIRE)) {
		if (!appletMainLoop())
			__atomic_store_n(&exit_wanted, 1, __ATOMIC_RELEASE);
		/* no log line while the screen is held: the log holds its own lock when it prints */
		if (mutexTryLock(&screen_lock)) {
			if (screen_on)
				consoleUpdate(NULL);
			mutexUnlock(&screen_lock);
		}
		nx2p_note("messages");
		svcSleepThread(100000000LL);
	}
	nx2p_thread_done();
}

int nx2p_app_open(void)
{
	struct nx2p_step s;
	mutexInit(&screen_lock);
	nx2p_begin(&s, NX2P_PREBOOT, PH("APP.LOCK"), "appletLockExit()");
	appletHook(&cookie, on_event, NULL);
	Result rc = appletLockExit();
	locked = R_SUCCEEDED(rc);
	(void)nx2p_end(&s, locked, rc, "the game cannot be closed in the middle of a measurement");
	nx2p_begin(&s, NX2P_PREBOOT, PH("APP.PAD"), "padConfigureInput(8, standard)");
	padConfigureInput(8, HidNpadStyleSet_NpadStandard);
	padInitializeAny(&pad);
	(void)nx2p_end(&s, 1, 0, NULL);
	int bad = nx2p_screen_open();
	nx2p_begin(&s, NX2P_PREBOOT, PH("APP.PUMP"), "threadCreate(applet)");
	rc = threadCreate(&pump, pump_main, NULL, NULL, 0x8000, 0x2B, -2);
	if (R_SUCCEEDED(rc) && R_FAILED(rc = threadStart(&pump)))
		threadClose(&pump);
	pump_on = R_SUCCEEDED(rc);
	return nx2p_end(&s, pump_on, rc, NULL) || bad ? -1 : 0;
}

void nx2p_app_close(void)
{
	struct nx2p_step s;
	if (pump_on) {
		nx2p_begin(&s, NX2P_PREBOOT, PH("APP.PUMP"), "threadWaitForExit(applet)");
		pump_stop = 1;
		threadWaitForExit(&pump);
		threadClose(&pump);
		pump_on = 0;
		(void)nx2p_end(&s, 1, 0, NULL);
	}
	nx2p_screen_close();
	if (locked) {
		appletUnhook(&cookie);
		nx2p_begin(&s, NX2P_PREBOOT, PH("APP.LOCK"), "appletUnlockExit()");
		Result rc = appletUnlockExit();
		(void)nx2p_end(&s, R_SUCCEEDED(rc), rc, NULL);
		locked = 0;
	}
}

int nx2p_screen_open(void)
{
	struct nx2p_step s;
	if (screen_on)
		return 0;
	nx2p_begin(&s, NX2P_PREBOOT, PH("APP.SCREEN"), "consoleInit()");
	mutexLock(&screen_lock);
	PrintConsole *c = consoleInit(NULL);
	screen_on = c != NULL;
	mutexUnlock(&screen_lock);
	int bad = nx2p_end(&s, screen_on, (uint64_t)(uintptr_t)c, NULL);
	if (!bad)
		nx2p_log_screen(nx2p_screen_print);
	return bad;
}

void nx2p_screen_close(void)
{
	if (!screen_on)
		return;
	nx2p_log_screen(NULL);
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_PREBOOT, PH("APP.SCREEN"), "consoleExit()");
	mutexLock(&screen_lock);
	screen_on = 0;
	consoleExit(NULL);
	mutexUnlock(&screen_lock);
	(void)nx2p_end(&s, 1, 0, NULL);
}

void nx2p_screen_print(const char *line)
{
	/* called with the log's lock held, perhaps while another thread that has
	 * the screen crashed: never wait here for long */
	int got = 0;
	for (int i = 0; i < 40 && !(got = mutexTryLock(&screen_lock)); i++)
		svcSleepThread(2500000LL);
	if (!got)
		return;
	if (screen_on)
		printf("%.79s\n", line);
	mutexUnlock(&screen_lock);
}

void nx2p_screen_clear(void)
{
	mutexLock(&screen_lock);
	if (screen_on)
		consoleClear();
	mutexUnlock(&screen_lock);
}

void *nx2p_pad(void) { return &pad; }

uint32_t nx2p_keys(void)
{
	padUpdate(&pad);
	u64 k = padGetButtonsDown(&pad);
	return (k & HidNpadButton_A ? NX2P_KEY_A : 0) | (k & HidNpadButton_B ? NX2P_KEY_B : 0) | (k & HidNpadButton_X ? NX2P_KEY_X : 0) |
	       (k & HidNpadButton_Y ? NX2P_KEY_Y : 0) | (k & HidNpadButton_Plus ? NX2P_KEY_PLUS : 0) |
	       (k & HidNpadButton_Minus ? NX2P_KEY_MINUS : 0) | (k & HidNpadButton_AnyUp ? NX2P_KEY_UP : 0) |
	       (k & HidNpadButton_AnyDown ? NX2P_KEY_DOWN : 0);
}

int nx2p_app_exit_wanted(void) { return __atomic_load_n(&exit_wanted, __ATOMIC_ACQUIRE); }
