/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ipcbus.h>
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

/* The signed manifest verifier is deliberately absent until its trust anchor
 * and signature format are landed. Production installation therefore fails
 * closed at oem install-manifest; add that verifier before enabling writes. */
static int production_verify_manifest(void *private, const uint8_t *data,
					      size_t length, int *active_slot)
{
	(void)private;
	(void)data;
	(void)length;
	if (active_slot)
		*active_slot = -1;
	return ENOTSUP;
}

typedef struct bridge_loop {
	install_state state;
	fastboot_bridge_client client;
	int error;
} bridge_loop;

static int bridge_event(void *private, const fastboot_bridge_event *event)
{
	bridge_loop *loop = private;
	const char *value = "";
	int error, reply_error;

	if (event->kind && !strcmp(event->kind, "session-reset")) {
		install_reset_session(&loop->state);
		return 0;
	}
	error = install_handle_event(&loop->state, event, &value);
	if (!event->id)
		return error;
	if (!error && loop->state.authorize_pending) {
		error = fastboot_bridge_authorize(&loop->client,
				loop->state.allow_names,
				loop->state.allow_guids,
				loop->state.allow_count);
		if (!error)
			loop->state.authorize_pending = false;
	}
	if (error) {
		value = loop->state.last_error[0] ? loop->state.last_error :
			strerror(error);
		reply_error = fastboot_bridge_reply(&loop->client, event->id,
							-error, "FAIL", value);
	} else {
		reply_error = fastboot_bridge_reply(&loop->client, event->id, 0,
							"OKAY", value);
	}
	if (reply_error && reply_error != ESTALE) {
		loop->error = reply_error;
		return reply_error;
	}
	return 0;
}

static int run_bridge(bridge_loop *loop)
{
	int bus, error;
	if ((bus = ipcbus_create()) < 0)
		return errno;
	if ((error = fastboot_bridge_open(&loop->client, bus, bridge_event, loop))) {
		ipcbus_destroy(bus);
		return error;
	}
	printf("fastboot-installd: bridge claimed\n");
	fflush(stdout);
	for (;;) {
		error = fastboot_bridge_poll(&loop->client, -1);
		if (error && error != EINTR)
			break;
		if (loop->error) {
			error = loop->error;
			break;
		}
	}
	(void)fastboot_bridge_close(&loop->client);
	ipcbus_destroy(bus);
	return error;
}

int main(int argc, char **argv)
{
	static bridge_loop loop;
	const char *manifest = INSTALL_MANIFEST_PATH;
	char mode[16];
	int error;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--manifest") && i + 1 < argc)
			manifest = argv[++i];
		else {
			fprintf(stderr, "Usage: %s [--manifest PATH]\n", argv[0]);
			return 2;
		}
	}
	if (!cmdline_value(mode, sizeof(mode), "install_mode") ||
	    strcmp(mode, "fastboot"))
		return 0;
	if ((error = install_init(&loop.state, manifest, false, false))) {
		fprintf(stderr, "fastboot-installd: %s: %s\n", manifest,
			strerror(error));
		return 1;
	}
	loop.state.verify_manifest = production_verify_manifest;
	if ((error = run_bridge(&loop)))
		fprintf(stderr, "fastboot-installd: %s\n", strerror(error));
	install_cleanup(&loop.state);
	return error ? 1 : 0;
}
