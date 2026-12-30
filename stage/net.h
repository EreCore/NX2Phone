/* SPDX-License-Identifier: GPL-2.0-or-later
 * The phone's way into the internet: a network card of the guest kernel whose
 * other end are sockets of the console (kernel/net). For Android it is a wired
 * network with fixed addresses (tools/disk/app_icons.py, "network").
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_NET_H
#define NX2P_NET_H
#include <stdint.h>

/* On the main thread now and then, while the phone runs. The card is there as
 * soon as the console has a network and the phone knows the time. It goes with
 * the kernel (nx2k_stop), before that net_end. */
void net_poll(uint64_t now);
void net_end(void);
#endif
