/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_DESKTOP_SHELL_NETWORK_H
#define AUXILIARYOS_DESKTOP_SHELL_NETWORK_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DESKTOP_SHELL_WIFI_ROOT "/system/network/Wifi"

typedef struct desktop_shell_network{
	/* The network service knows at least one wifi radio. */
	bool wifi_present;
	/* Some radio is associated and authorized. */
	bool wifi_connected;
}desktop_shell_network;

/* Reads every radio's State under root (DESKTOP_SHELL_WIFI_ROOT when NULL). */
extern int desktop_shell_network_read(int bus,const char *root,desktop_shell_network *network);

#ifdef __cplusplus
}
#endif

#endif
