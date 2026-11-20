/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <ipcbus.h>
#include "install.h"
#include "testd.h"

typedef struct test_daemon {
	install_state state;
	fastboot_bridge_client client;
	int error;
} test_daemon;

static void write_ready(const char *status_path)
{
	char path[256];
	int fd;
	snprintf(path, sizeof(path), "%s.ready", status_path);
	if ((fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600)) >= 0)
		close(fd);
}

static int daemon_event(void *private, const fastboot_bridge_event *event)
{
	test_daemon *daemon = private;
	const char *value;
	int error = install_handle_event(&daemon->state, event, &value);
	if (!error && daemon->state.authorize_pending) {
		error = fastboot_bridge_authorize(&daemon->client,
				daemon->state.allow_names,
				daemon->state.allow_guids,
				daemon->state.allow_count);
		if (!error)
			daemon->state.authorize_pending = false;
	}
	if (error) {
		value = daemon->state.last_error[0] ?
			daemon->state.last_error : strerror(error);
		if (fastboot_bridge_reply(&daemon->client, event->id, -error,
					  "FAIL", value)) {
			daemon->error = errno;
			return errno;
		}
		return 0;
	}
	if (fastboot_bridge_reply(&daemon->client, event->id, 0, "OKAY",
				  value)) {
		daemon->error = errno;
		return errno;
	}
	return 0;
}

static void write_status(const char *path, install_state *state)
{
	FILE *file = fopen(path, "w");
	if (!file)
		return;
	fprintf(file, "downloads_ok=%u\n", state->downloads_ok);
	fprintf(file, "downloads_failed=%u\n", state->downloads_failed);
	fprintf(file, "flashes_ok=%u\n", state->flashes_ok);
	fprintf(file, "flashes_failed=%u\n", state->flashes_failed);
	fprintf(file, "erases_ok=%u\n", state->erases_ok);
	fprintf(file, "commit_failed=%u\n", state->commit_failed);
	fprintf(file, "committed=%u\n", state->committed);
	fprintf(file, "done=%u\n", state->done);
	fclose(file);
}

static void write_done(const char *status_path)
{
	char path[256];
	int fd;
	snprintf(path, sizeof(path), "%s.done", status_path);
	if ((fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600)) >= 0)
		close(fd);
}

int fastboot_test_daemon(const char *manifest, const char *status_path)
{
	static test_daemon daemon;
	int bus = -1, error;
	memset(&daemon, 0, sizeof(daemon));
	if ((error = install_init(&daemon.state, manifest, true, true)))
		return error;
	if ((bus = ipcbus_create()) < 0)
		error = errno;
	else if ((error = fastboot_bridge_open(&daemon.client, bus,
						daemon_event, &daemon))) {
		/* error carries the open failure */
	}
	if (error) {
		if (bus >= 0) ipcbus_destroy(bus);
		install_cleanup(&daemon.state);
		return error;
	}
	write_ready(status_path);
	while (!daemon.state.done && !daemon.error) {
		error = fastboot_bridge_poll(&daemon.client, -1);
		if (error && error != EINTR) {
			daemon.error = error;
			break;
		}
		if (daemon.client.error) {
			daemon.error = daemon.client.error;
			break;
		}
	}
	write_status(status_path, &daemon.state);
	write_done(status_path);
	fastboot_bridge_close(&daemon.client);
	ipcbus_destroy(bus);
	install_cleanup(&daemon.state);
	return daemon.error;
}
