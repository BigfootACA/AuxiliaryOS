/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_SESSIONS_H
#define AUXINSTALL_SESSIONS_H

#include <stdbool.h>
#include <sys/types.h>

/* The shell user may hold only a few of the sessions, so root clients always find a free one. */
#define AUXINSTALL_SHELL_ID 2000U
#define AUXINSTALL_MAX_SESSIONS 8U
#define AUXINSTALL_MAX_SHELL_SESSIONS 3U

/* One forked process per accepted client. */
struct auxinstall_sessions {
	struct {
		pid_t pid;
		bool shell;
	} slot[AUXINSTALL_MAX_SESSIONS];
	unsigned count;
	unsigned shell_count;
};

/* Decide from the peer credentials of a connected socket; EACCES for others, EBUSY when full. */
int auxinstall_sessions_admit(const struct auxinstall_sessions *sessions, int client,
	bool *shell);
void auxinstall_sessions_add(struct auxinstall_sessions *sessions, pid_t pid, bool shell);
bool auxinstall_sessions_remove(struct auxinstall_sessions *sessions, pid_t pid);

#endif
