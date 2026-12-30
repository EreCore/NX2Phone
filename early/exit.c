/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone - the way out, step by step on record.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * After main() the drivers close, then the loader takes this program out of
 * memory and starts the menu. It may do that only if no memory of the heap is
 * still lent to a driver or an image: otherwise it would hand out pages that
 * are not ours any more, and the game would end without a word (NX2PC,
 * host/horizon/main.c). So the heap is checked last, and if something is
 * left, the game is asked to close instead.
 */
#include <sys/stat.h>
#include <switch.h>

#include "nx2flight.h"
#include "early.h"
#include "nx2host.h"
#include "nx2p_log.h"

#define PH(x) NX2P_STAGE "." x

extern void __nx_win_exit(void) __attribute__((weak));
extern void __nx_gpu_exit(void) __attribute__((weak));
extern void userAppExit(void) __attribute__((weak));
extern void _gsvSyncExit(void) __attribute__((weak));
extern u32 __nx_applet_exit_mode;
void _serviceGuardCloseAll(void);
void _threadReleaseExited(void);
void NX_NORETURN __nx_exit(Result rc, LoaderReturnFn retaddr);

static int leave_how = NX2P_LEAVE_GAME;     /* also when exit() is called without nx2p_leave() */
static const char *leave_why = "exit() without nx2p_leave()";
static const char *leave_next;

void nx2p_leave(int how, const char *why)
{
	leave_how = how;
	leave_why = why;
}

void nx2p_leave_to(const char *program) { leave_next = program; }

#define STEP(phase, call) do { \
	struct nx2p_step s_; \
	nx2p_begin(&s_, NX2P_PREBOOT, PH(phase), #call); \
	call; \
	(void)nx2p_end(&s_, 1, 0, NULL); \
} while (0)

static int menu_there(const char *path)
{
	struct stat sb;
	return !stat(path, &sb) && S_ISREG(sb.st_mode);
}

void __appExit(void)
{
	const char *menu = leave_next && menu_there(leave_next) ? leave_next : "sdmc:/hbmenu.nro";
	if (userAppExit)
		STEP("EXIT.USER", userAppExit());
	if (__nx_gpu_exit)
		STEP("EXIT.GPU", __nx_gpu_exit());
	if (__nx_win_exit)
		STEP("EXIT.WINDOW", __nx_win_exit());
	/* Its thread has a stack of its own, a block of the heap that is taken
	 * until it ends: every way back to the menu since S4 ended there. */
	STEP("EXIT.FLIGHT", nx2flight_card_close());
	STEP("EXIT.THREADS", _threadReleaseExited());
	int odd = nx2h_audit_heap("exit", 1);
	int to_menu = leave_how == NX2P_LEAVE_MENU && !odd && envHasNextLoad() && menu_there(menu);
	if (to_menu)
		to_menu = R_SUCCEEDED(envSetNextLoad(menu, menu));
	__nx_applet_exit_mode = to_menu ? 0 : 1;
	nx2p_log(NX2P_PREBOOT, NX2P_K, PH("EXIT.HEAP"), odd ? "WARN" : "INFO", "%d blocks of the heap are not plain memory | %s | %s", odd,
		 leave_why, !to_menu ? "the game closes" : menu == leave_next ? "it starts again" : "back to the menu");
	nx2p_log_close(leave_why);
	fsdevUnmountAll();
	fsExit();
	timeExit();
	hidExit();
	appletExit();
	smExit();
}

void NX_NORETURN __libnx_exit(int rc)
{
	(void)rc;
	__appExit();
	_serviceGuardCloseAll();
	if (_gsvSyncExit)
		_gsvSyncExit();
	_threadReleaseExited();
	__nx_exit(0, envGetExitFuncPtr());
}
