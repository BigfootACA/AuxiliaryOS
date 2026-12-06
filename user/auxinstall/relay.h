/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_RELAY_H
#define AUXINSTALL_RELAY_H

#include <sys/types.h>

/* How long a client may sit on the last output of a finished child, and a child on SIGTERM. */
#define AUXINSTALL_RELAY_DRAIN_TIMEOUT 2000

/*
 * Carry the provider stream between a client and a child's socket until either ends: the client
 * closing, the child exiting (watched through the pidfd) or an error. A non-zero return says why.
 */
int auxinstall_relay_copy(int client, int provider, int child);

/* Make the child leave and reap it; SIGKILL follows SIGTERM after the drain timeout. */
void auxinstall_relay_stop(pid_t child, int pidfd);

#endif
