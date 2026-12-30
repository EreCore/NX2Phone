/* SPDX-License-Identifier: GPL-2.0-or-later
 * Check the package in the directory of the running executable.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_ENV_MANIFEST_H
#define NX2P_ENV_MANIFEST_H

/* A NULL status denotes a manifest or I/O error. Returns the first error,
 * but still checks later files unless the poll function requests exit. */
typedef void (*env_report_fn)(unsigned line, const char *name, const char *status, int error);
int env_check_manifest(const char *executable, int (*poll)(void), env_report_fn report);

#endif
