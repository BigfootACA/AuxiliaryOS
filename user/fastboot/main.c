/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ipcbus.h>
#include <sys/reboot.h>
#include "install.h"

static bool cmdline_value(char *out, size_t length, const char *key)
{
	static char line[4096];
	char needle[64];
	int fd, used;
	ssize_t got;
	if (snprintf(needle, sizeof(needle), "%s=", key) < 0 ||
	    (fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC)) < 0)
		return false;
	got = read(fd, line, sizeof(line) - 1);
	close(fd);
	if (got <= 0)
		return false;
	line[got] = 0;
	for (char *token = strtok(line, " \t\r\n"); token;
	     token = strtok(NULL, " \t\r\n")) {
		if (strncmp(token, needle, strlen(needle)))
			continue;
		used = snprintf(out, length, "%s", token + strlen(needle));
		return used >= 0 && (size_t)used < length;
	}
	return false;
}

typedef struct bridge_loop {
	install_state *state;
	fastboot_bridge_client client;
	int error;
} bridge_loop;

static int bridge_event(void *private, const fastboot_bridge_event *event)
{
	bridge_loop *loop = private;
	const char *code, *value;
	int error = install_handle_event(loop->state, event, &code, &value);
	if (!error && loop->state->authorize_pending) {
		error = fastboot_bridge_authorize(&loop->client,
				loop->state->allow_names,
				loop->state->allow_guids,
				loop->state->allow_count);
		if (!error)
			loop->state->authorize_pending = false;
	}
	if (error)
		return error;
	if (fastboot_bridge_reply(&loop->client, event->id,
				  0, code, value)) {
		loop->error = errno;
		return errno;
	}
	return 0;
}

static int run_bridge(install_state *state)
{
	bridge_loop loop = { .state = state };
	int bus, error;
	if ((bus = ipcbus_create()) < 0)
		return errno;
	if ((error = fastboot_bridge_open(&loop.client, bus, bridge_event, &loop))) {
		ipcbus_destroy(bus);
		return error;
	}
	if ((error = fastboot_bridge_authorize(&loop.client, state->allow_names,
					       state->allow_guids,
					       state->allow_count))) {
		(void)fastboot_bridge_close(&loop.client);
		ipcbus_destroy(bus);
		return error;
	}
	for (;;) {
		char target[32];
		if ((error = fastboot_bridge_poll(&loop.client, -1))) {
			if (error == EINTR) continue;
			break;
		}
		if (loop.error) {
			error = loop.error;
			break;
		}
		if (install_take_reboot(state, target, sizeof(target))) {
			sleep(1);
			if (target[0])
				error = reboot_with_arg(RB_AUTOBOOT, target);
			else
				error = reboot(RB_AUTOBOOT);
			if (error) {
				error = errno;
				break;
			}
		}
	}
	(void)fastboot_bridge_close(&loop.client);
	ipcbus_destroy(bus);
	return error;
}

int main(int argc, char **argv)
{
	const char *manifest = INSTALL_MANIFEST_PATH;
	bool tcp = false, test = false;
	unsigned sessions = 0;
	int port = 5554, error;
	static install_state state;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--tcp") && i + 1 < argc)
			tcp = true, port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--manifest") && i + 1 < argc)
			manifest = argv[++i];
		else if (!strcmp(argv[i], "--test"))
			test = true;
		else if (!strcmp(argv[i], "--sessions") && i + 1 < argc)
			sessions = (unsigned)strtoul(argv[++i], NULL, 10);
		else {
			fprintf(stderr, "Usage: %s [--tcp PORT] [--manifest PATH] "
				"[--test] [--sessions N]\n", argv[0]);
			return 2;
		}
	}
	if ((error = install_init(&state, manifest, test))) {
		fprintf(stderr, "fastboot-installd: %s: %s\n", manifest, strerror(error));
		return 1;
	}
	if (tcp) {
		error = install_tcp_server(&state, port, sessions);
		install_cleanup(&state);
		return error ? 1 : 0;
	}
	char mode[16];
	if (!cmdline_value(mode, sizeof(mode), "install_mode") ||
	    strcmp(mode, "fastboot")) {
		install_cleanup(&state);
		return 0;
	}
	error = run_bridge(&state);
	install_cleanup(&state);
	if (error) fprintf(stderr, "fastboot-installd: %s\n", strerror(error));
	return error ? 1 : 0;
}
