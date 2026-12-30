/* SPDX-License-Identifier: GPL-2.0-or-later
 * Apps without the shell that Zygote starts them with.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Every app starts afresh here (tools/disk/dexpatch.py), and for that
 * Zygote runs
 *   sh -c "/system/bin/app_process32 /system/bin/app_process64 ... 'argument'"
 * The shell starts the wrapper (guest/start/nx2wrap.cpp) as a child and waits
 * until the app has ended. So beside each app stood a shell with 19 MiB that
 * did nothing, and before each app two programs were started for nothing. The
 * runtime does what the two do and starts the app in the shell's place.
 */
#ifndef NX2_WRAPPED_H
#define NX2_WRAPPED_H
/* The arguments of the app's program ([0] is its path) if path and argv are
 * that call; Zygote has been told the number of the process then. One block,
 * for free(). NULL: something else, or not written the way we know. Called by
 * the process itself, in execve(). */
char **nx2_wrapped_args(const char *path, char *const *argv);

/* How large the stacks of a program's threads are, told to our bionic and ART
 * (os/patches/bionic, os/patches/art/0010) as NX2_STACKS="<KiB of native code in
 * a Java thread>,<KiB of a native thread>". A stack is memory from the start
 * here, and 472 threads of the system had 1 MiB each, of which they use a tenth.
 * The user's own apps, dex2oat and whatever decodes sound and pictures keep the
 * sizes of every phone ("0,0"). Returns envp if it says so already, else a new
 * list in one block that uses its strings. */
char **nx2_stacks_env(const char *path, char *const *argv, char **envp);
#endif
