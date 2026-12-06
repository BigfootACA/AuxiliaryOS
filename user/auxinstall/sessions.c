/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "sessions.h"

#include <errno.h>
#include <sys/socket.h>

int auxinstall_sessions_admit(const struct auxinstall_sessions *sessions, int client,
	bool *shell)
{
	struct ucred peer;
	socklen_t size = sizeof(peer);

	if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &peer, &size))
		return errno;
	if (peer.uid == 0)
		*shell = false;
	else if (peer.uid == AUXINSTALL_SHELL_ID && peer.gid == AUXINSTALL_SHELL_ID)
		*shell = true;
	else
		return EACCES;
	if (sessions->count >= AUXINSTALL_MAX_SESSIONS ||
		(*shell && sessions->shell_count >= AUXINSTALL_MAX_SHELL_SESSIONS))
		return EBUSY;
	return 0;
}

void auxinstall_sessions_add(struct auxinstall_sessions *sessions, pid_t pid, bool shell)
{
	for (unsigned index = 0; index < AUXINSTALL_MAX_SESSIONS; index++) {
		if (sessions->slot[index].pid)
			continue;
		sessions->slot[index].pid = pid;
		sessions->slot[index].shell = shell;
		sessions->count++;
		if (shell)
			sessions->shell_count++;
		return;
	}
}

bool auxinstall_sessions_remove(struct auxinstall_sessions *sessions, pid_t pid)
{
	for (unsigned index = 0; pid > 0 && index < AUXINSTALL_MAX_SESSIONS; index++) {
		if (sessions->slot[index].pid != pid)
			continue;
		if (sessions->slot[index].shell)
			sessions->shell_count--;
		sessions->slot[index].pid = 0;
		sessions->count--;
		return true;
	}
	return false;
}
