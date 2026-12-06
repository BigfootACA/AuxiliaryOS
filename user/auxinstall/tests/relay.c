// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../relay.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/pidfd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static unsigned int checks;
static unsigned int failures;

static void check(int condition, const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL auxinstall relay: %s\n", name);
	}
}

static int64_t now_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now))
		return 0;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* A stand-in for the mount helper: it only waits, and may be told to ignore SIGTERM. */
static pid_t spawn_waiter(bool ignore_term)
{
	int ready[2];
	pid_t child;
	char byte = 'r';

	if (pipe(ready))
		return -1;
	child = fork();
	if (!child) {
		if (ignore_term)
			(void)signal(SIGTERM, SIG_IGN);
		(void)write(ready[1], &byte, 1);
		for (;;)
			(void)poll(NULL, 0, -1);
	}
	close(ready[1]);
	if (child > 0 && read(ready[0], &byte, 1) != 1)
		child = -1;
	close(ready[0]);
	return child;
}

/* The relay as its own process: the test keeps only its own ends, so closing them is a real hangup. */
static pid_t spawn_relay(const int client[2], const int provider[2], int helper)
{
	pid_t relay = fork();
	int result;

	if (relay)
		return relay;
	close(client[1]);
	close(provider[1]);
	result = auxinstall_relay_copy(client[0], provider[0], helper);
	_exit(result > 0 && result < 256 ? result : 255);
}

/* Wait for a process to end through its pidfd, without polling in a loop. */
static bool exits_within(pid_t pid, int timeout, int *status)
{
	int pidfd = pidfd_open(pid, 0);
	struct pollfd event = {.fd = pidfd, .events = POLLIN};
	bool done = pidfd >= 0 && poll(&event, 1, timeout) > 0;

	if (pidfd >= 0)
		close(pidfd);
	if (done)
		done = waitpid(pid, status, 0) == pid;
	return done;
}

static void put_down(pid_t child)
{
	int status;

	(void)kill(child, SIGKILL);
	(void)waitpid(child, &status, 0);
}

static void make_pairs(int client[2], int provider[2])
{
	check(!socketpair(AF_UNIX, SOCK_STREAM, 0, client) &&
		!socketpair(AF_UNIX, SOCK_STREAM, 0, provider), "create the client and provider sockets");
}

/* A client that hangs up while the helper has stopped reading must not hold the relay. */
static void test_hangup_when_full(void)
{
	static const char block[4096];
	struct pollfd writable;
	int client[2], provider[2], helper_fd, status = -1;
	size_t sent = 0;
	pid_t helper, relay;

	/* The helper starts first, so that it holds no copy of the sockets that are closed below. */
	helper = spawn_waiter(false);
	helper_fd = pidfd_open(helper, 0);
	make_pairs(client, provider);
	check(helper > 0 && helper_fd >= 0, "start a helper that never reads");
	relay = spawn_relay(client, provider, helper_fd);
	close(client[0]);
	close(provider[0]);
	check(relay > 0 && fcntl(client[1], F_SETFL, O_NONBLOCK) == 0, "start the relay");
	for (;;) {
		ssize_t written = write(client[1], block, sizeof(block));

		if (written > 0) {
			sent += (size_t)written;
			continue;
		}
		if (errno != EAGAIN)
			break;
		/* Full for now: stop when the relay no longer takes anything. */
		writable = (struct pollfd){.fd = client[1], .events = POLLOUT};
		if (poll(&writable, 1, 300) <= 0)
			break;
	}
	check(sent > 65536, "the buffers of the relay and both sockets are full");
	check(!exits_within(relay, 300, &status), "the relay stays behind a helper that reads nothing");
	close(client[1]);
	check(exits_within(relay, 5000, &status) && WIFEXITED(status) && WEXITSTATUS(status) == EPIPE,
		"the relay ends when the client hangs up while both buffers are full");
	if (kill(relay, 0) == 0)
		put_down(relay);
	close(provider[1]);
	close(helper_fd);
	put_down(helper);
}

/* The ordinary case: a client that closes with nothing pending. */
static void test_hangup(void)
{
	int client[2], provider[2], helper_fd, status = -1;
	pid_t helper, relay;

	helper = spawn_waiter(false);
	helper_fd = pidfd_open(helper, 0);
	make_pairs(client, provider);
	relay = spawn_relay(client, provider, helper_fd);
	close(client[0]);
	close(provider[0]);
	close(client[1]);
	check(exits_within(relay, 5000, &status) && WIFEXITED(status) && WEXITSTATUS(status) == EPIPE,
		"the relay ends when an idle client closes");
	if (kill(relay, 0) == 0)
		put_down(relay);
	close(provider[1]);
	close(helper_fd);
	put_down(helper);
}

/* A helper that exits ends the relay, after the client has had what the helper wrote. */
static void test_helper_exit(void)
{
	static const char words[] = "last words";
	char received[sizeof(words)] = {0};
	struct pollfd event;
	int client[2], provider[2], helper_fd, status = -1;
	size_t size = 0;
	pid_t helper, relay;

	helper = spawn_waiter(false);
	helper_fd = pidfd_open(helper, 0);
	make_pairs(client, provider);
	relay = spawn_relay(client, provider, helper_fd);
	close(client[0]);
	close(provider[0]);
	check(write(provider[1], words, sizeof(words) - 1) == (ssize_t)sizeof(words) - 1, "the helper writes");
	close(provider[1]);
	(void)kill(helper, SIGKILL);
	while (size < sizeof(words) - 1) {
		ssize_t count;

		event = (struct pollfd){.fd = client[1], .events = POLLIN};
		if (poll(&event, 1, 5000) <= 0)
			break;
		count = read(client[1], received + size, sizeof(words) - 1 - size);
		if (count <= 0)
			break;
		size += (size_t)count;
	}
	check(size == sizeof(words) - 1 && !memcmp(received, words, size), "the client gets what the helper wrote");
	check(exits_within(relay, 5000, &status) && WIFEXITED(status) && WEXITSTATUS(status) == ECHILD,
		"the relay ends when its helper has exited");
	event = (struct pollfd){.fd = client[1], .events = POLLIN};
	check(poll(&event, 1, 1000) > 0 && read(client[1], received, 1) == 0, "the client is let go");
	if (kill(relay, 0) == 0)
		put_down(relay);
	close(client[1]);
	close(helper_fd);
	(void)waitpid(helper, &status, 0);
}

/* A helper that ignores SIGTERM is killed after the drain timeout instead of holding the relay. */
static void test_stop(void)
{
	int helper_fd;
	int64_t started;
	pid_t helper;

	helper = spawn_waiter(false);
	helper_fd = pidfd_open(helper, 0);
	started = now_ms();
	auxinstall_relay_stop(helper, helper_fd);
	check(now_ms() - started < AUXINSTALL_RELAY_DRAIN_TIMEOUT && kill(helper, 0) < 0, "a helper that obeys SIGTERM is gone at once");
	close(helper_fd);
	helper = spawn_waiter(true);
	helper_fd = pidfd_open(helper, 0);
	started = now_ms();
	auxinstall_relay_stop(helper, helper_fd);
	check(now_ms() - started >= AUXINSTALL_RELAY_DRAIN_TIMEOUT - 100 && kill(helper, 0) < 0,
		"a helper that ignores SIGTERM is killed after the drain timeout");
	close(helper_fd);
}

int main(void)
{
	test_hangup_when_full();
	test_hangup();
	test_helper_exit();
	test_stop();
	printf("auxinstall relay: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
