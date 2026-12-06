// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../sessions.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define FLOOD 12U

static unsigned int checks;
static unsigned int failures;

static void check(int condition, const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL auxinstall sessions: %s\n", name);
	}
}

static socklen_t make_address(struct sockaddr_un *address)
{
	int length;

	*address = (struct sockaddr_un){.sun_family = AF_UNIX};
	length = snprintf(address->sun_path + 1, sizeof(address->sun_path) - 1,
		"auxinstall.sessions.%d", (int)getpid());
	return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + (size_t)length);
}

static int open_listener(const struct sockaddr_un *address, socklen_t length)
{
	int listener = socket(AF_UNIX, SOCK_STREAM, 0);

	if (listener >= 0 && (bind(listener, (const struct sockaddr *)address, length) ||
		listen(listener, FLOOD + 4))) {
		close(listener);
		return -1;
	}
	return listener;
}

/* A peer with the given identity that connects and then sits idle until it is told to go. */
static pid_t spawn_peer(uid_t uid, unsigned count, const struct sockaddr_un *address,
	socklen_t length, int ready[2], int go[2])
{
	pid_t child = fork();
	char byte = 'r';

	if (child)
		return child;
	if (uid && (setgid(uid) || setuid(uid)))
		_exit(2);
	for (unsigned index = 0; index < count; index++) {
		int fd = socket(AF_UNIX, SOCK_STREAM, 0);

		if (fd < 0 || connect(fd, (const struct sockaddr *)address, length))
			_exit(3);
	}
	(void)write(ready[1], &byte, 1);
	(void)read(go[0], &byte, 1);
	_exit(0);
}

static int accept_client(int listener, struct auxinstall_sessions *sessions, bool *shell)
{
	int client = accept(listener, NULL, NULL);

	return client < 0 ? -1 : auxinstall_sessions_admit(sessions, client, shell);
}

static void test_table(void)
{
	struct auxinstall_sessions sessions = {0};

	auxinstall_sessions_add(&sessions, 100, true);
	auxinstall_sessions_add(&sessions, 101, false);
	check(sessions.count == 2 && sessions.shell_count == 1, "sessions are counted by kind");
	check(!auxinstall_sessions_remove(&sessions, 0) && !auxinstall_sessions_remove(&sessions, 7),
		"an unknown process is not a session");
	check(auxinstall_sessions_remove(&sessions, 100) && sessions.count == 1 &&
		!sessions.shell_count, "a finished shell session is released");
	check(auxinstall_sessions_remove(&sessions, 101) && !sessions.count,
		"a finished root session is released");
}

/* An idle flood from the shell user must leave room for root peers. */
static void test_flood(void)
{
	struct auxinstall_sessions sessions = {0};
	struct sockaddr_un address;
	/* One more than root can have, so that the last connection is the one refused. */
	unsigned root_clients = AUXINSTALL_MAX_SESSIONS - AUXINSTALL_MAX_SHELL_SESSIONS + 1;
	unsigned admitted = 0, refused = 0, root_admitted = 0;
	int listener, ready[2], go[2], status = -1, error = 0, refused_client = -1;
	bool shell = false;
	pid_t flooder, root_peer, other, next = 100, first = 0;
	socklen_t length = make_address(&address);
	char byte = 0;

	listener = open_listener(&address, length);
	check(listener >= 0 && !pipe(ready) && !pipe(go), "create the listener and the pipes");
	flooder = spawn_peer(AUXINSTALL_SHELL_ID, FLOOD, &address, length, ready, go);
	check(flooder > 0 && read(ready[0], &byte, 1) == 1, "the shell user opens its idle flood");
	for (unsigned index = 0; index < FLOOD; index++) {
		int client = accept(listener, NULL, NULL);

		error = client < 0 ? -1 : auxinstall_sessions_admit(&sessions, client, &shell);
		if (!error) {
			if (!first)
				first = next;
			auxinstall_sessions_add(&sessions, next++, shell);
			admitted++;
		} else if (error == EBUSY && shell) {
			refused++;
			refused_client = client;
		}
	}
	check(admitted == AUXINSTALL_MAX_SHELL_SESSIONS && refused == FLOOD - admitted &&
		sessions.shell_count == AUXINSTALL_MAX_SHELL_SESSIONS,
		"the shell user is held to its share of the sessions");
	check(sessions.count < AUXINSTALL_MAX_SESSIONS, "sessions stay free for root");
	root_peer = spawn_peer(0, root_clients, &address, length, ready, go);
	check(root_peer > 0 && read(ready[0], &byte, 1) == 1, "root opens its connections");
	for (unsigned index = 0; index < root_clients; index++) {
		error = accept_client(listener, &sessions, &shell);
		if (error)
			break;
		check(!shell, "root peers are not counted against the shell share");
		auxinstall_sessions_add(&sessions, next++, shell);
		root_admitted++;
	}
	check(root_admitted == AUXINSTALL_MAX_SESSIONS - AUXINSTALL_MAX_SHELL_SESSIONS &&
		error == EBUSY, "root fills every session the shell user does not hold");
	check(auxinstall_sessions_remove(&sessions, first) &&
		sessions.shell_count == AUXINSTALL_MAX_SHELL_SESSIONS - 1, "a shell session ends");
	check(refused_client >= 0 && !auxinstall_sessions_admit(&sessions, refused_client, &shell) &&
		shell, "the shell user gets the session back");
	other = spawn_peer(1000, 1, &address, length, ready, go);
	check(other > 0 && read(ready[0], &byte, 1) == 1, "another user connects");
	check(accept_client(listener, &sessions, &shell) == EACCES, "other users are never admitted");
	check(write(go[1], "gggg", 4) == 4, "release the peers");
	close(go[1]);
	for (unsigned index = 0; index < 3; index++)
		(void)waitpid(-1, &status, 0);
	close(listener);
}

int main(void)
{
	test_table();
	test_flood();
	printf("auxinstall sessions: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
