/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <ipcbus.h>
#include "install.h"
#include "testd.h"

typedef struct test_daemon {
	install_state state;
	fastboot_bridge_client client;
	int error;
	int64_t last_activity;
	bool test_authorization;
	bool session_reset_checked;
	bool pending_disconnect_fast;
	int active_slot;
} test_daemon;

static bool cmdline_word(char *out, size_t length, const char *key)
{
	static char line[1024];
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

static int test_verify_manifest(void *opaque, const uint8_t *data, size_t length,
				int *active_slot)
{
	test_daemon *daemon = opaque;
	(void)data;
	(void)length;
	if (!daemon->test_authorization || !active_slot ||
	    daemon->active_slot < 0)
		return EACCES;
	*active_slot = daemon->active_slot;
	return 0;
}

static int64_t monotonic_ms(void)
{
	struct timespec now;
	if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
		return 0;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void write_ready(const char *status_path)
{
	char path[256];
	int fd;
	snprintf(path, sizeof(path), "%s.ready", status_path);
	if ((fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600)) >= 0)
		close(fd);
}

static void daemon_progress(void *private)
{
	test_daemon *daemon = private;
	(void)fastboot_bridge_progress(&daemon->client);
}

static int bridge_call_without_generation(int bus, const char *method)
{
	ipcbus_writer writer;
	ipcbus_result result = {0};
	int error;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	error = ipcbus_call_method_writer(bus, FASTBOOT_BRIDGE_PATH, method,
					 &writer, &result);
	ipcbus_writer_fini(&writer);
	if (error < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(bus, &result);
	return error;
}

static int daemon_bridge_abi(test_daemon *daemon)
{
	int progress = bridge_call_without_generation(daemon->client.bus,
						      "Progress");
	int abort = bridge_call_without_generation(daemon->client.bus, "Abort");
	if (!progress || !abort) {
		daemon->state.last_error[0] = 0;
		return EPROTO;
	}
	return 0;
}

static int daemon_usb_disconnect(void)
{
	ipcbus_result result = {0};
	int bus = ipcbus_create();
	int error;
	if (bus < 0)
		return errno;
	error = ipcbus_call_method(bus, "/test/usb/fastboot-wire",
				   "Disconnect", NULL, &result);
	if (error < 0) {
		error = errno;
		goto out;
	}
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(bus, &result);
out:
	ipcbus_destroy(bus);
	return error;
}

static int daemon_event(void *private, const fastboot_bridge_event *event)
{
	test_daemon *daemon = private;
	const char *value;
	bool download_event = !strcmp(event->kind, "download-begin") ||
		!strcmp(event->kind, "download-data") ||
		!strcmp(event->kind, "download-end");
	int reply_error;
	if (download_event)
		daemon->last_activity = monotonic_ms();
	if (event->kind && !strcmp(event->kind, "session-reset")) {
		fastboot_bridge_event erase = {
			.kind = "erase",
			.text = "small",
		};
		const char *ignored;
		bool was_authorized = daemon->state.authorization_verified;
		install_reset_session(&daemon->state);
		daemon->session_reset_checked = was_authorized &&
			!daemon->state.authorization_verified &&
			install_handle_event(&daemon->state, &erase, &ignored) ==
				EACCES;
		daemon->last_activity = 0;
		return 0;
	}
	if (event->kind && !strcmp(event->kind, "oem") && event->text &&
	    !strcmp(event->text, "test-disconnect")) {
		if (!event->id)
			return EINVAL;
		reply_error = fastboot_bridge_reply(&daemon->client, event->id, 0,
						    "OKAY", "");
		if (reply_error && reply_error != ESTALE) {
			daemon->error = reply_error;
			return reply_error;
		}
		usleep(100000);
		int error = daemon_usb_disconnect();
		if (error)
			daemon->error = error;
		return 0;
	}
	if (event->kind && !strcmp(event->kind, "oem") && event->text &&
	    !strcmp(event->text, "test-session-reset")) {
		int error = daemon->session_reset_checked ? 0 : EACCES;
		if (!event->id)
			return error;
		reply_error = fastboot_bridge_reply(&daemon->client, event->id,
						    error ? -error : 0,
						    error ? "FAIL" : "OKAY",
						    error ? "session reset did not revoke erase authorization" : "");
		if (reply_error && reply_error != ESTALE)
			daemon->error = reply_error;
		return 0;
	}
	if (event->kind && !strcmp(event->kind, "oem") && event->text &&
	    !strcmp(event->text, "test-disconnect-pending")) {
		int64_t started = monotonic_ms();
		int error = daemon_usb_disconnect();
		int64_t elapsed = monotonic_ms() - started;
		daemon->pending_disconnect_fast = !error && elapsed < 1200;
		if (event->id) {
			reply_error = fastboot_bridge_reply(&daemon->client, event->id,
						    -ECANCELED, "FAIL",
						    "USB session disconnected");
			if (reply_error && reply_error != ESTALE)
				daemon->error = reply_error;
		}
		return 0;
	}
	if (event->kind && !strcmp(event->kind, "oem") && event->text &&
	    !strcmp(event->text, "test-pending-disconnect")) {
		int error = daemon->pending_disconnect_fast ? 0 : ETIMEDOUT;
		if (!event->id)
			return error;
		reply_error = fastboot_bridge_reply(&daemon->client, event->id,
						    error ? -error : 0,
						    error ? "FAIL" : "OKAY",
						    error ? "USB disable waited for bridge timeout" : "");
		if (reply_error && reply_error != ESTALE)
			daemon->error = reply_error;
		return 0;
	}
	if (event->kind && !strcmp(event->kind, "oem") && event->text &&
	    !strcmp(event->text, "test-bridge-abi")) {
		int error = daemon_bridge_abi(daemon);
		if (!event->id)
			return error;
		reply_error = fastboot_bridge_reply(&daemon->client, event->id,
						   error ? -error : 0,
						   error ? "FAIL" : "OKAY",
						   error ? "generation optional" :
						   "");
		if (reply_error && reply_error != ESTALE)
			daemon->error = reply_error;
		return 0;
	}
	if (event->kind && !strcmp(event->kind, "oem") && event->text &&
	    !strcmp(event->text, "test-abort")) {
		int error = fastboot_bridge_abort(&daemon->client);
		if (!event->id)
			return error;
		reply_error = fastboot_bridge_reply(&daemon->client, event->id,
						   error ? -error : 0,
						   error ? "FAIL" : "OKAY",
						   error ? strerror(error) : "");
		if (reply_error && reply_error != ESTALE)
			daemon->error = reply_error;
		return 0;
	}
	if (event->kind && !strcmp(event->kind, "oem") && event->text &&
	    !strcmp(event->text, "test-token")) {
		fastboot_bridge_event forged = {
			.kind = "flash",
			.text = "system",
			.generation = daemon->client.generation,
			.token = daemon->state.staged_token + 1,
		};
		const char *ignored;
		int error = install_handle_event(&daemon->state, &forged, &ignored);
		if (error == ESTALE)
			error = 0;
		else
			error = error ? error : EPROTO;
		if (!event->id)
			return error;
		reply_error = fastboot_bridge_reply(&daemon->client, event->id,
						   error ? -error : 0,
						   error ? "FAIL" : "OKAY",
						   error ? strerror(error) : "");
		if (reply_error && reply_error != ESTALE)
			daemon->error = reply_error;
		return 0;
	}
	int error = install_handle_event(&daemon->state, event, &value);
	if (!event->id)
		return error;
	if (!error && daemon->state.authorize_pending) {
		install_drop_download(&daemon->state);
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
		reply_error = fastboot_bridge_reply(&daemon->client, event->id,
						   -error, "FAIL", value);
		if (reply_error && reply_error != ESTALE) {
			daemon->error = reply_error;
			return reply_error;
		}
		return 0;
	}
	reply_error = fastboot_bridge_reply(&daemon->client, event->id, 0,
					   "OKAY", value);
	if (reply_error && reply_error != ESTALE) {
		daemon->error = reply_error;
		return reply_error;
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
	daemon.active_slot = -1;
	{
		char slot[8], enabled[8];
		if (cmdline_word(slot, sizeof(slot), "fastboot_active_slot")) {
			if (!strcmp(slot, "a")) daemon.active_slot = 0;
			else if (!strcmp(slot, "b")) daemon.active_slot = 1;
		}
		daemon.test_authorization =
			cmdline_word(enabled, sizeof(enabled),
				     "fastboot_test_authorization") &&
			strcmp(enabled, "0");
	}
	if ((error = install_init(&daemon.state, manifest, true, true)))
		return error;
	daemon.state.verify_manifest = test_verify_manifest;
	daemon.state.verify_manifest_private = &daemon;
	daemon.state.progress = daemon_progress;
	daemon.state.progress_private = &daemon;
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
	daemon.last_activity = monotonic_ms();
	while (!daemon.state.done && !daemon.error) {
		int timeout = -1;
		int64_t remaining;
		if (daemon.state.downloading || daemon.state.downloaded) {
			remaining = (daemon.state.downloading ? 30000 : 60000) -
				(monotonic_ms() - daemon.last_activity);
			if (remaining <= 0)
				timeout = 0;
			else
				timeout = remaining > INT_MAX ? INT_MAX : (int)remaining;
		}
		error = fastboot_bridge_poll(&daemon.client, timeout);
		if (error && error != EINTR) {
			daemon.error = error;
			break;
		}
		if (daemon.client.error) {
			daemon.error = daemon.client.error;
			break;
		}
		if (daemon.state.downloading &&
		    monotonic_ms() - daemon.last_activity > 30000) {
			install_abort_download(&daemon.state, ETIMEDOUT);
			(void)fastboot_bridge_abort(&daemon.client);
		}
		if (daemon.state.downloaded &&
		    monotonic_ms() - daemon.last_activity > 60000) {
			install_drop_download(&daemon.state);
			daemon.state.have_expected_download = false;
			daemon.state.have_expected_image = false;
			(void)fastboot_bridge_abort(&daemon.client);
		}
	}
	write_status(status_path, &daemon.state);
	write_done(status_path);
	fastboot_bridge_close(&daemon.client);
	ipcbus_destroy(bus);
	install_cleanup(&daemon.state);
	return daemon.error;
}
