/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone - names, version and credit: the only place they are written.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_BUILD_H
#define NX2P_BUILD_H

#define NX2P_NAME   "NX2Phone"
/* plain ASCII: every console font and every log viewer shows it */
#define NX2P_CREDIT "Project maintainer: EreCore (Dean Schroeder)"
#define NX2P_AUTHOR "EreCore (Dean Schroeder)"

/* set by CMakeLists.txt */
#ifndef NX2P_VERSION
#define NX2P_VERSION "0.0.0"
#endif
/* the commit is in nx2p_commit.h */

/* everything NX2Phone writes on the card lies below these two */
#define NX2P_DIAG_ROOT "sdmc:/NX2Diagnostics/NX2Phone"
#define NX2P_APP_ROOT  "sdmc:/switch/NX2Phone"
#endif
