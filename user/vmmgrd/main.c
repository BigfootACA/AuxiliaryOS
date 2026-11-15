// SPDX-License-Identifier: LGPL-3.0-or-later
#include "bus.h"
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct vmmgr_server server;
static volatile sig_atomic_t stopping;

static void stop(int signal_number)
{
	(void)signal_number;
	stopping = 1;
}

static void child_changed(int signal_number)
{
	(void)signal_number;
}

static int startup(void)
{
	const char *value = getenv("ESYSMGR_STARTUP_FD");
	char *end;
	long fd;

	if (!value)
		return 0;
	errno = 0;
	fd = strtol(value, &end, 10);
	if (errno || !*value || *end || fd < 3 || fd > INT_MAX)
		return EINVAL;
	if (write(fd, "OK\n", 3) != 3) {
		int error = errno ? errno : EIO;

		close(fd);
		return error;
	}
	close(fd);
	return 0;
}

int main(int argc, char **argv)
{
	int error;

	if (argc == 2 && !strcmp(argv[1], "--help")) {
		puts("Usage: vmmgrd [--allow-uid UID ...]");
		return 0;
	}
	if (geteuid()) {
		fputs("vmmgrd: service credential required\n", stderr);
		return 1;
	}
	if (signal(SIGTERM, stop) == SIG_ERR || signal(SIGINT, stop) == SIG_ERR ||
	    signal(SIGPIPE, SIG_IGN) == SIG_ERR)
		return 1;
	struct sigaction action = { .sa_handler = child_changed };

	sigemptyset(&action.sa_mask);
	if (sigaction(SIGCHLD, &action, NULL))
		return 1;
	error = vmmgr_server_open(&server, VMMGR_PATH, NULL);
	if (error) {
		fprintf(stderr, "vmmgrd: publish: %s\n", strerror(error));
		return 1;
	}
	for (int i = 1; i < argc; i += 2) {
		char *end;
		unsigned long uid;

		if (strcmp(argv[i], "--allow-uid") || i + 1 == argc ||
		    server.manager.allowed_count == VMMGR_MAX_CLIENTS) {
			error = EINVAL;
			break;
		}
		errno = 0;
		uid = strtoul(argv[i + 1], &end, 10);
		if (errno || !*argv[i + 1] || *end || argv[i + 1][0] == '-' ||
		    uid >= UINT32_MAX) {
			error = EINVAL;
			break;
		}
		if (!vmmgr_allowed(&server.manager, uid))
			server.manager.allowed[server.manager.allowed_count++] =
				uid;
	}
	if (!error) {
		error = vmmgr_runtime_open(&server);
		if (error == ENOTSUP || error == ENODEV || error == ENOENT)
			error = 0;
	}
	if (!error)
		error = vmmgr_publish_ready(&server);
	if (!error)
		error = startup();
	while (!error && !stopping) {
		if (ipcbus_poll(server.bus, vmmgr_poll_timeout(&server)) < 0 &&
		    errno != EINTR)
			error = errno;
		vmmgr_runtime_sweep(&server);
		vmmgr_bindings_prune(&server);
		vmmgr_operations_prune(&server);
	}
	if (vmmgr_server_close(&server) && !error)
		error = EIO;
	return error ? 1 : 0;
}
