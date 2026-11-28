// SPDX-License-Identifier: LGPL-3.0-or-later
#include <errno.h>
#include <fcntl.h>
#include <ipcbus.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define SERVICE "/system/vmmgrd"
extern const unsigned char vmmgr_guest_start[], vmmgr_guest_end[];
static unsigned int passed, failed;
static uint64_t epoch, instance, revision;
static char vm[192], life[128], operation[192];
static int serial = -1;
static bool removed, stopped, event_running, event_stopped, event_removed;
static bool event_payload_valid, event_destroyed, event_destroyed_committed;
static bool event_state_forbidden;
static bool event_oom, event_oom_reason, event_lost, event_resynced,
	event_sequence_gap;
static unsigned event_oom_count;
static bool event_exit_diagnostic;
static int64_t event_error;
static uint64_t event_sequence, event_last_sequence, event_time;
static int guest_exit_notify = -1, guest_exit_proceed = -1;
static int guest_exit_callback_notify = -1, guest_exit_callback_proceed = -1;
static int guest_reaped_notify = -1;

static void observe(int bus, int sub, const ipcbus_message *msg, void *data);

static const char *runtime_test_case(void)
{
	static char selected[16] = "all";
	static bool loaded;
	char command_line[1024];
	FILE *file;

	if (loaded)
		return selected;
	loaded = true;
	file = fopen("/proc/cmdline", "r");
	if (!file || !fgets(command_line, sizeof(command_line), file)) {
		if (file)
			fclose(file);
		return selected;
	}
	fclose(file);
	for (char *save = NULL, *word = strtok_r(command_line, " \n", &save);
	     word; word = strtok_r(NULL, " \n", &save)) {
		static const char prefix[] = "vmmgr_test_case=";

		if (strncmp(word, prefix, sizeof(prefix) - 1))
			continue;
		if (!strcmp(word + sizeof(prefix) - 1, "m1") ||
		    !strcmp(word + sizeof(prefix) - 1, "m2") ||
		    !strcmp(word + sizeof(prefix) - 1, "oom") ||
		    !strcmp(word + sizeof(prefix) - 1, "overlap-waitpid") ||
		    !strcmp(word + sizeof(prefix) - 1, "overlap-failed"))
			strcpy(selected, word + sizeof(prefix) - 1);
		break;
	}
	return selected;
}

static void check(bool ok, const char *name)
{
	printf("vmmgrd runtime: %s: %s\n", ok ? "PASS" : "FAIL", name);
	if (ok)
		passed++;
	else
		failed++;
}

static int alive(int bus, ipcbus_call *call, const ipcbus_message *msg,
		 void *data)
{
	(void)bus;
	(void)call;
	(void)msg;
	(void)data;
	return 0;
}

static int invoke(int bus, const char *path, const char *method,
		  ipcbus_value *args, ipcbus_result *result)
{
	result->timeout_ms = 15000;
	if (ipcbus_call_method(bus, path, method, args, result) < 0)
		return -errno;
	return result->status;
}

static int action_timeout(int bus, const char *method, const char *request,
			  unsigned int timeout)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result result = { 0 };

	ipcbus_value_set(args, "epoch", ipcbus_value_int(epoch));
	ipcbus_value_set(args, "instance", ipcbus_value_int(instance));
	ipcbus_value_set(args, "request", ipcbus_value_string(request));
	if (!strcmp(method, "Start"))
		ipcbus_value_set(args, "expected_revision",
				 ipcbus_value_int(revision));
	if (!strcmp(method, "Stop") && timeout)
		ipcbus_value_set(args, "timeout_ms", ipcbus_value_int(timeout));
	int status = invoke(bus, vm, method, args, &result);
	const char *op = ipcbus_view_string(
		ipcbus_view_get(result.value, "operation"), NULL);

	if (op && strlen(op) < sizeof(operation))
		strcpy(operation, op);
	if (status)
		printf("vmmgrd runtime: %s status=%d\n", method, status);

	if (!status && !strcmp(method, "Console"))
		serial = ipcbus_view_take_fd(
			ipcbus_view_get(result.value, "stream"));
	ipcbus_result_release(bus, &result);
	ipcbus_value_free(args);
	return status;
}

static int action(int bus, const char *method, const char *request)
{
	return action_timeout(bus, method, request, 0);
}

static bool state(int bus, const char *wanted)
{
	ipcbus_result result = { 0 };
	bool ok = false;
	int64_t value;

	if (!ipcbus_read_property(bus, vm, "Status", &result)) {
		const char *s = ipcbus_view_string(
			ipcbus_view_get(result.value, "state"), NULL);

		ok = s && !strcmp(s, wanted);
		if (ipcbus_view_int(ipcbus_view_get(result.value, "revision"),
				    &value))
			revision = value;
		ipcbus_result_release(bus, &result);
	}
	return ok;
}

static int64_t reserved(int bus)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result result = { 0 };
	int64_t value = -1;

	if (!invoke(bus, SERVICE, "GetLimits", args, &result))
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_get(result.value,
								"reserved"),
						"vms"),
				&value);
	ipcbus_result_release(bus, &result);
	ipcbus_value_free(args);
	return value;
}

static int create(int bus, int image, const char *lease_path,
		  const char *request)
{
	ipcbus_value *args = ipcbus_value_map(), *config = ipcbus_value_map();
	ipcbus_value *images = ipcbus_value_map(),
		     *lifetime = ipcbus_value_map();
	ipcbus_result result = { 0 };
	int64_t value;

	ipcbus_value_set(args, "version", ipcbus_value_int(1));
	ipcbus_value_set(args, "request", ipcbus_value_string(request));
	ipcbus_value_set(args, "platform_generation", ipcbus_value_int(1));
	ipcbus_value_set(args, "name", ipcbus_value_string("runtime"));
	ipcbus_value_set(config, "architecture", ipcbus_value_string("arm64"));
	ipcbus_value_set(config, "cpus", ipcbus_value_int(1));
	ipcbus_value_set(config, "memory_bytes", ipcbus_value_int(2 * 1048576));
	ipcbus_value_set(config, "memory_model", ipcbus_value_string("host"));
	ipcbus_value_set(config, "format", ipcbus_value_string("raw"));
	ipcbus_value_set(config, "cmdline", ipcbus_value_string(""));
	ipcbus_value *device = ipcbus_value_map(),
		     *devices = ipcbus_value_array();

	ipcbus_value_set(device, "type", ipcbus_value_string("pl011"));
	ipcbus_value_set(device, "backend", ipcbus_value_string("console"));
	ipcbus_value_append(devices, device);
	ipcbus_value_set(config, "devices", devices);
	ipcbus_value_set(args, "config", config);
	ipcbus_value_set(args, "resources", ipcbus_value_map());
	ipcbus_value_set(images, "kernel", ipcbus_value_fd(image));
	ipcbus_value_set(args, "images", images);
	ipcbus_value_set(lifetime, "path", ipcbus_value_string(lease_path));
	ipcbus_value_set(lifetime, "member", ipcbus_value_string("Lifetime"));
	ipcbus_value_set(args, "lifetime", lifetime);
	int status = invoke(bus, SERVICE, "Create", args, &result);
	const char *op = ipcbus_view_string(
		ipcbus_view_get(result.value, "operation"), NULL);

	if (op && strlen(op) < sizeof(operation))
		strcpy(operation, op);

	if (!status) {
		const char *path = ipcbus_view_string(
			ipcbus_view_get(result.value, "vm"), NULL);

		if (!path || strlen(path) >= sizeof(vm) ||
		    !ipcbus_view_int(ipcbus_view_get(result.value, "epoch"),
				     &value))
			status = -EPROTO;
		else {
			strcpy(vm, path);
			epoch = value;
			if (ipcbus_view_int(ipcbus_view_get(result.value,
							    "instance"),
					    &value))
				instance = value;
			else
				status = -EPROTO;
		}
	}
	ipcbus_result_release(bus, &result);
	ipcbus_value_free(args);
	return status;
}

static bool text(const char *expected)
{
	char buf[256] = { 0 };
	size_t used = 0;

	while (serial >= 0 && used < sizeof(buf) - 1) {
		struct pollfd fd = { serial, POLLIN, 0 };

		if (poll(&fd, 1, 10000) <= 0)
			return false;
		ssize_t n = read(serial, buf + used, sizeof(buf) - 1 - used);

		if (n <= 0)
			return false;
		used += n;
		if (strstr(buf, expected))
			return true;
	}
	return false;
}

static bool guest_marker(char expected)
{
	struct pollfd fd = { guest_exit_notify, POLLIN | POLLHUP, 0 };
	char marker;

	if (guest_exit_notify < 0 || poll(&fd, 1, 15000) <= 0 ||
	    read(guest_exit_notify, &marker, 1) != 1)
		return false;
	return marker == expected;
}

static bool guest_exit_callback_marker(char expected)
{
	struct pollfd fd = { guest_exit_callback_notify, POLLIN | POLLHUP, 0 };
	char marker;

	if (guest_exit_callback_notify < 0 || poll(&fd, 1, 15000) <= 0 ||
	    read(guest_exit_callback_notify, &marker, 1) != 1)
		return false;
	return marker == expected;
}

static bool guest_reaped_marker(void)
{
	struct pollfd fd = { guest_reaped_notify, POLLIN | POLLHUP, 0 };
	char marker;

	if (guest_reaped_notify < 0 || poll(&fd, 1, 15000) <= 0 ||
	    read(guest_reaped_notify, &marker, 1) != 1)
		return false;
	return marker == 'W';
}

struct async_action {
	bool done;
	int status;
};

static void async_action_done(int bus, int handle, const ipcbus_message *msg,
			      void *data)
{
	struct async_action *action = data;

	(void)bus;
	(void)handle;
	action->status = msg->error ? -msg->error : msg->status;
	action->done = true;
}

static int start_stop_async(int bus, struct async_action *action)
{
	ipcbus_value *args = ipcbus_value_map();

	ipcbus_value_set(args, "epoch", ipcbus_value_int(epoch));
	ipcbus_value_set(args, "instance", ipcbus_value_int(instance));
	ipcbus_value_set(args, "request",
			 ipcbus_value_string("stop-after-guest-exit"));
	ipcbus_value_set(args, "timeout_ms", ipcbus_value_int(1));
	action->done = false;
	action->status = -ETIMEDOUT;
	int call = ipcbus_call_method_async(bus, vm, "Stop", args, 5000,
					   async_action_done, action);

	ipcbus_value_free(args);
	return call;
}

static bool reservation_released(int bus)
{
	for (unsigned int attempt = 0; attempt < 200; attempt++) {
		if (!reserved(bus))
			return true;
		usleep(10000);
	}
	return false;
}

static bool find_lease_state(int bus, const char *wanted)
{
	for (unsigned int attempt = 0; attempt < 200; attempt++) {
		if (state(bus, wanted))
			return true;
		usleep(10000);
	}
	return false;
}

static void guest_exit_stop_overlap(int bus, int image, bool wait_for_sweep)
{
	char lease_path[128];
	bool released;
	int sub, status;

	snprintf(lease_path, sizeof(lease_path),
		 "/test/vmmgrd/overlap/%d", getpid());
	event_stopped = false;
	status = create(bus, image, lease_path, "guest-exit-overlap");
	check(!status && state(bus, "stopped"),
	      "overlap creates a public VM before guest exit");
	sub = bus >= 0 ? ipcbus_subscribe(bus, vm, "Events", observe, NULL) : -1;
	check(sub >= 0 && !action(bus, "Console", "overlap-console") &&
	      !action(bus, "Start", "overlap-start") && text("VMMGR_GUEST_READY\n"),
	      "overlap starts a real worker through the public API");
	check(serial >= 0 && write(serial, "q", 1) == 1,
	      "overlap requests a real guest shutdown");
	check(guest_marker('F'),
	      "worker publishes guest-exit before its child exits");
	if (wait_for_sweep) {
		check(guest_exit_callback_marker('C'),
		      "manager holds the guest-exit fact before its sweep");
		check(guest_exit_proceed >= 0 && write(guest_exit_proceed, "x", 1) == 1,
		      "test releases the worker after the guest-exit fact");
		check(guest_marker('P'), "worker leaves the guest-exit gate");
		check(guest_exit_callback_proceed >= 0 &&
		      write(guest_exit_callback_proceed, "x", 1) == 1,
		      "test releases the manager callback after waitpid");
		for (unsigned int attempt = 0; attempt < 150 && !event_stopped;
		     attempt++)
			(void)ipcbus_poll(bus, 100);
		check(state(bus, "stopped") || state(bus, "destroyed"),
		      "authoritative Status records the committed guest exit");
		check(guest_reaped_marker(), "daemon sweep observes the real worker waitpid");
		released = reservation_released(bus);
		check(released,
		      "waitpid-first sweep releases the deferred guest-exit VM");
		check(find_lease_state(bus, "destroyed"),
		      "waitpid-first sweep publishes terminal VM teardown");
	} else {
		struct async_action stop;

		check(guest_exit_callback_marker('C'),
		      "manager holds guest-exit before the failed Stop ordering");
		check(guest_exit_proceed >= 0 && write(guest_exit_proceed, "x", 1) == 1,
		      "test lets the exited worker reach waitpid before Stop");
		check(guest_marker('P'), "worker leaves the guest-exit gate before Stop");
		int call = start_stop_async(bus, &stop);

		check(call >= 0,
		      "public Stop is queued after the worker exits");
		check(guest_exit_callback_proceed >= 0 &&
		      write(guest_exit_callback_proceed, "x", 1) == 1,
		      "test releases the guest-exit callback for Stop ordering");
		for (unsigned int attempt = 0; call >= 0 && !stop.done && attempt < 150;
		     attempt++)
			(void)ipcbus_poll(bus, 100);
		check(state(bus, "stopped") || state(bus, "failed") ||
		      state(bus, "destroyed"),
		      "manager commits the guest-exit fact before Stop completion");
		check(guest_reaped_marker(), "daemon sweep observes waitpid before Stop");
		status = stop.done ? stop.status : -ETIMEDOUT;
		check(status < 0,
		      "Stop after guest-exit reports the exited worker failure");
		check(state(bus, "failed") || state(bus, "destroyed"),
		      "failed Stop preserves the terminal VM state");
		released = reservation_released(bus);
		check(released,
		      "FAILED Stop still consumes guest-exit and releases the VM");
	}
	if (sub >= 0)
		ipcbus_close(sub);
	if (serial >= 0) {
		close(serial);
		serial = -1;
	}
	if (guest_exit_notify >= 0) {
		close(guest_exit_notify);
		guest_exit_notify = -1;
	}
	if (guest_exit_proceed >= 0) {
		close(guest_exit_proceed);
		guest_exit_proceed = -1;
	}
	if (guest_exit_callback_notify >= 0) {
		close(guest_exit_callback_notify);
		guest_exit_callback_notify = -1;
	}
	if (guest_exit_callback_proceed >= 0) {
		close(guest_exit_callback_proceed);
		guest_exit_callback_proceed = -1;
	}
	if (guest_reaped_notify >= 0) {
		close(guest_reaped_notify);
		guest_reaped_notify = -1;
	}
}

static void observe(int bus, int sub, const ipcbus_message *msg, void *data)
{
	(void)bus;
	(void)sub;
	(void)data;
	if (msg->type == IPCBUS_MSG_LOST) {
		ipcbus_result status = { 0 };
		ipcbus_view last_exit;

		event_lost = true;
		if (!ipcbus_read_property(bus, vm, "Status", &status)) {
			last_exit = ipcbus_view_get(status.value, "last_exit");
			event_resynced = ipcbus_view_string(
				ipcbus_view_get(status.value, "state"), NULL) != NULL &&
				(ipcbus_view_type(last_exit) == IPCBUS_TYPE_MAP ||
				 ipcbus_view_is_null(last_exit));
			ipcbus_result_release(bus, &status);
		}
		return;
	}
	if (msg->type == IPCBUS_MSG_EVENT) {
		const char *kind = ipcbus_view_string(
			ipcbus_view_get(msg->value, "kind"), NULL);
		const char *operation = ipcbus_view_string(
			ipcbus_view_get(msg->value, "operation"), NULL);
		int64_t sequence, monotonic_ns;
		int64_t event_epoch, event_instance, event_revision;
		ipcbus_view detail;

		if (!kind || !ipcbus_view_int(
			ipcbus_view_get(msg->value, "sequence"), &sequence) ||
			!ipcbus_view_int(ipcbus_view_get(msg->value, "monotonic_ns"),
				&monotonic_ns) || sequence <= 0 || monotonic_ns <= 0)
			event_payload_valid = false;
		else {
			if (event_last_sequence &&
			    (uint64_t)sequence != event_last_sequence + 1)
				event_sequence_gap = true;
			event_last_sequence = (uint64_t)sequence;
			detail = ipcbus_view_get(msg->value, "detail");
			event_payload_valid = ipcbus_view_int(
			ipcbus_view_get(msg->value,"epoch"),&event_epoch) &&
			ipcbus_view_int(ipcbus_view_get(msg->value,"instance"),
				&event_instance) &&
			ipcbus_view_int(ipcbus_view_get(msg->value,"revision"),
				&event_revision) && event_epoch>0 && event_instance>0 &&
			event_revision>0 && ipcbus_view_type(
				ipcbus_view_get(msg->value,"detail"))==IPCBUS_TYPE_MAP &&
			(ipcbus_view_is_null(ipcbus_view_get(msg->value,"operation")) ||
			 operation != NULL);
			event_sequence = (uint64_t)sequence;
			event_time = (uint64_t)monotonic_ns;
			if (kind && !strcmp(kind, "guest-exit")) {
				const char *reason = ipcbus_view_string(
					ipcbus_view_get(detail, "reason"), NULL);

				event_exit_diagnostic = reason &&
					!strcmp(reason, "guest-shutdown");
			}
			if (kind && !strcmp(kind, "oom")) {
				const char *reason = ipcbus_view_string(
					ipcbus_view_get(detail, "reason"), NULL);

				event_oom = true;
				event_oom_count++;
				event_oom_reason = reason && !strcmp(reason, "oom");
				(void)ipcbus_view_int(ipcbus_view_get(detail, "errno"),
						      &event_error);
			}
		}
		if (kind && !strcmp(kind, "removed")) {
			event_removed = true;
			event_destroyed = true;
		ipcbus_result status={0};
		if(!ipcbus_read_property(bus,vm,"Status",&status)){
			const char *state=ipcbus_view_string(
				ipcbus_view_get(status.value,"state"),NULL);
			event_destroyed_committed=state&&!strcmp(state,"destroyed");
			ipcbus_result_release(bus,&status);
		}
		}
		if (kind && !strcmp(kind, "state"))
			event_state_forbidden = true;
		if (kind && !strcmp(kind, "guest-exit"))
			event_stopped = true;
		return;
	}
	if (msg->type == IPCBUS_MSG_HANGUP)
		removed = true;
	if (msg->type == IPCBUS_MSG_CHANGED) {
		const char *state = ipcbus_view_string(
			ipcbus_view_get(msg->value, "state"), NULL);

		if (state && !strcmp(state, "destroyed"))
			removed = true;
		if (state && !strcmp(state, "stopped"))
			stopped = true;
	}
}

static void expired(int bus, int sub, const ipcbus_message *msg, void *data)
{
	(void)bus;
	(void)sub;
	if (msg->type == IPCBUS_MSG_HANGUP)
		*(bool *)data = true;
}

static void failed_operation(int bus)
{
	uint64_t valid = revision;

	revision = 0;
	check(action(bus, "Start", "stale-start") == -ESTALE,
	      "stale revision rejects Start before changing VM");
	revision = valid;
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result result = { 0 };

	ipcbus_value_set(args, "request", ipcbus_value_string("stale-start"));
	const char *path = NULL;
	int status = invoke(bus, SERVICE, "FindRequest", args, &result);

	if (!status)
		path = ipcbus_view_string(
			ipcbus_view_get(result.value, "operation"), NULL);
	check(!status && path && !strcmp(path, operation),
	      "FindRequest recovers failed operation metadata");
	ipcbus_result_release(bus, &result);
	if (!ipcbus_read_property(bus, operation, "Status", &result)) {
		const char *s = ipcbus_view_string(
			ipcbus_view_get(result.value, "state"), NULL);

		check(s && !strcmp(s, "failed"),
		      "retained operation preserves failure status");
	} else {
		check(false, "retained operation preserves failure status");
	}
	ipcbus_result_release(bus, &result);
	ipcbus_value_free(args);
	check(state(bus, "stopped") && reserved(bus) == 1,
	      "failed Start changes no state or reservation");
}

struct identity {
	uint64_t epoch, instance, revision;
	char path[192];
	char operation[192];
};

static void denied(uid_t uid, int image)
{
	int status, results[2], channel[2];

	if (pipe(channel)) {
		check(false, "permission child result pipe");
		return;
	}
	pid_t child = fork();

	if (!child) {
		close(channel[0]);
		passed = failed = 0;
		if (setgid(uid) || setuid(uid))
			_exit(2);
		int bus = ipcbus_create();
		static const char *const methods[] = { "Start", "Stop",
						       "Destroy", "Console" };

		for (unsigned int i = 0; i < ARRAY_SIZE(methods); i++)
			check(action(bus, methods[i], "foreign") == -EACCES,
			      "another uid cannot control VM or acquire console");
		ipcbus_result result = { 0 };

		static const char *const properties[] = { "Identity", "Status",
							  "Configuration",
							  "Limits", "Usage" };

		for (unsigned int i = 0; i < ARRAY_SIZE(properties); i++) {
			check(ipcbus_read_property(bus, vm, properties[i],
						   &result) < 0 &&
				      errno == EACCES,
			      "another uid cannot read private property");
			check(ipcbus_watch_property(bus, vm, properties[i],
						    observe, NULL) < 0 &&
				      errno == EACCES,
			      "another uid cannot watch private property");
		}
		check(ipcbus_subscribe(bus, vm, "Events", observe, NULL) < 0 &&
			      errno == EACCES,
		      "another uid cannot subscribe private events");
		check(ipcbus_read_property(bus, operation, "Status", &result) <
				      0 &&
			      errno == EACCES,
		      "another uid cannot read private operation");
		check(ipcbus_watch_property(bus, operation, "Status", observe,
					    NULL) < 0 &&
			      errno == EACCES,
		      "another uid cannot watch private operation");
		ipcbus_value *cancel = ipcbus_value_map();

		ipcbus_value_set(cancel, "epoch", ipcbus_value_int(epoch));
		ipcbus_value_set(cancel, "instance",
				 ipcbus_value_int(instance));
		check(invoke(bus, operation, "Cancel", cancel, &result) ==
			      -EACCES,
		      "another uid cannot cancel private operation");
		ipcbus_result_release(bus, &result);
		ipcbus_value_free(cancel);
		check(create(bus, image, life, "forged-lifetime") == -EACCES,
		      "caller cannot claim another connection's lifetime");
		ipcbus_value *raw = ipcbus_value_map();

		ipcbus_value_set(raw, "version", ipcbus_value_int(1));
		ipcbus_value_set(raw, "platform-generation",
				 ipcbus_value_int(1));
		ipcbus_value_set(raw, "name", ipcbus_value_string("bypass"));
		check(invoke(bus, "/kernel/virt", "Create", raw, &result) ==
			      -EACCES,
		      "unprivileged client cannot bypass manager through kernel virt");
		ipcbus_result_release(bus, &result);
		ipcbus_value_free(raw);
		ipcbus_destroy(bus);
		results[0] = passed;
		results[1] = failed;
		write(channel[1], results, sizeof(results));
		_exit(failed ? 1 : 0);
	}
	close(channel[1]);
	bool got = read(channel[0], results, sizeof(results)) ==
		   sizeof(results);

	check(child > 0 && got && waitpid(child, &status, 0) == child &&
		      WIFEXITED(status) && !WEXITSTATUS(status),
	      "isolated uid rejects unauthorized calls");
	if (got) {
		passed += results[0];
		failed += results[1];
	}
	close(channel[0]);
}

static void client_death(int image, bool disconnect)
{
	int information[2], gate[2], status;
	struct identity id;

	if (pipe(information) || pipe(gate)) {
		check(false, "lease client pipes");
		return;
	}
	pid_t client = fork();

	if (!client) {
		close(information[0]);
		close(gate[1]);
		if (setgid(1001) || setuid(1001))
			_exit(2);
		int bus = ipcbus_create();

		snprintf(life, sizeof(life), "/test/vmmgrd/owner/%d", getpid());
		int member = ipcbus_create_method(bus, life, "Lifetime", alive,
						  NULL);

		if (member < 0 || create(bus, image, life, "owned-create") ||
		    !state(bus, "stopped") ||
		    action(bus, "Console", "owned-console") ||
		    action(bus, "Start", "owned-start") ||
		    !text("VMMGR_GUEST_READY\n"))
			_exit(3);
		id = (struct identity){ .epoch = epoch,
					.instance = instance,
					.revision = revision };
		strcpy(id.path, vm);
		strcpy(id.operation, operation);
		if (write(information[1], &id, sizeof(id)) != sizeof(id))
			_exit(4);
		char command;

		if (read(gate[0], &command, 1) != 1)
			_exit(5);
		if (disconnect) {
			ipcbus_close(member);
			if (read(gate[0], &command, 1) != 1)
				_exit(6);
		}
		_exit(0);
	}
	close(information[1]);
	close(gate[0]);
	struct pollfd fd = { information[0], POLLIN | POLLHUP, 0 };
	bool created = client > 0 && poll(&fd, 1, 15000) > 0 &&
		       read(information[0], &id, sizeof(id)) == sizeof(id);

	check(created, "authorized nonroot uid creates and runs its own VM");
	close(information[0]);
	if (created) {
		epoch = id.epoch;
		instance = id.instance;
		revision = id.revision;
		strcpy(vm, id.path);
		strcpy(operation, id.operation);
		int bus = ipcbus_create();

		check(action(bus, "Stop", "root-foreign") == -EACCES,
		      "root public control has no cross-uid override");
		denied(1002, image);
		removed = false;
		int sub =
			ipcbus_watch_property(bus, vm, "Status", observe, NULL);

		write(gate[1], "x", 1);
		while (!removed && ipcbus_poll(bus, 15000) > 0) {
		}
		check(sub >= 0 && removed,
		      disconnect ?
			      "closing creator lifetime reclaims a running VM" :
			      "client process death reclaims a running VM");
		if (sub >= 0)
			ipcbus_close(sub);
		if (disconnect)
			write(gate[1], "x", 1);
		ipcbus_destroy(bus);
	} else if (client > 0) {
		kill(client, SIGKILL);
	}
	close(gate[1]);
	check(client > 0 && waitpid(client, &status, 0) == client &&
		      WIFEXITED(status) && !WEXITSTATUS(status),
	      "creator client exits without orphan VM");
}

static void churn_client(int image, uid_t uid, unsigned int sequence)
{
	int result_pipe[2], child_status;

	if (pipe(result_pipe)) {
		check(false, "create churn client result pipe");
		return;
	}
	pid_t child = fork();

	if (!child) {
		close(result_pipe[0]);
		if (setgid(uid) || setuid(uid))
			_exit(2);
		int bus = ipcbus_create();
		char lease_path[128], request[64];

		snprintf(lease_path, sizeof(lease_path),
			 "/test/vmmgrd/churn/%u/%u", uid, sequence);
		snprintf(request, sizeof(request), "churn-%u-%u", uid, sequence);
		int member = bus >= 0 ? ipcbus_create_method(bus, lease_path,
								    "Lifetime", alive,
								    NULL) : -1;
		int error = member < 0 ? -errno : create(bus, image, lease_path,
								 request);

		if (bus >= 0)
			ipcbus_destroy(bus);
		int observer = ipcbus_create();
		int64_t left = -1;

		for (unsigned int attempt = 0; observer >= 0 && attempt < 200;
		     attempt++) {
			left = reserved(observer);
			if (!left)
				break;
			ipcbus_poll(observer, 10);
		}
		if (observer >= 0)
			ipcbus_destroy(observer);
		int answer = !error && left == 0 ? 0 : (error ? error : EBUSY);

		(void)write(result_pipe[1], &answer, sizeof(answer));
		_exit(answer ? 1 : 0);
	}
	close(result_pipe[1]);
	int answer = ECHILD;
	bool got = child > 0 && read(result_pipe[0], &answer, sizeof(answer)) ==
					 sizeof(answer);
	close(result_pipe[0]);
	bool exited = child > 0 && waitpid(child, &child_status, 0) == child &&
		      WIFEXITED(child_status) && !WEXITSTATUS(child_status);

	if (!got || answer)
		printf("vmmgrd runtime: churn uid=%u sequence=%u error=%d\n",
		       uid, sequence, answer);
	check(got && !answer && exited,
	      "multi-uid lease churn reclaims VM and preserves manager FD headroom");
}

#ifdef CONFIG_SELFTEST
static int reserved_uid(uid_t uid)
{
	int result_pipe[2], status;

	if (pipe(result_pipe))
		return -1;
	pid_t child = fork();

	if (!child) {
		close(result_pipe[0]);
		if (setgid(uid) || setuid(uid))
			_exit(2);
		int bus = ipcbus_create();
		int64_t value = bus >= 0 ? reserved(bus) : -1;

		if (bus >= 0)
			ipcbus_destroy(bus);
		(void)write(result_pipe[1], &value, sizeof(value));
		_exit(0);
	}
	close(result_pipe[1]);
	int64_t value = -1;
	bool got = child > 0 && read(result_pipe[0], &value, sizeof(value)) ==
					 sizeof(value);
	close(result_pipe[0]);
	if (child > 0)
		(void)waitpid(child, &status, 0);
	return got ? (int)value : -1;
}

static void pidfd_failure_owner_death(int image, int notify, int proceed)
{
	int child_status;

	pid_t child = fork();
	if (!child) {
		if (setgid(1001) || setuid(1001))
			_exit(2);
		int bus = ipcbus_create();
		char lease_path[128];

		snprintf(lease_path, sizeof(lease_path),
			 "/test/vmmgrd/pidfd-failure/%d", getpid());
		int member = bus >= 0 ? ipcbus_create_method(bus, lease_path,
								    "Lifetime", alive,
								    NULL) : -1;
		if (member < 0)
			_exit(3);
		(void)create(bus, image, lease_path, "pidfd-owner-death");
		_exit(4);
	}
	struct pollfd event = { .fd = notify, .events = POLLIN };
	bool injected = child > 0 && poll(&event, 1, 15000) > 0;
	char marker;

	if (injected)
		injected = read(notify, &marker, 1) == 1;
	if (child > 0)
		(void)kill(child, SIGKILL);
	(void)write(proceed, "x", 1);
	bool reaped = child > 0 && waitpid(child, &child_status, 0) == child &&
		      WIFSIGNALED(child_status) &&
		      WTERMSIG(child_status) == SIGKILL;
	int64_t remaining = -1;
	bool queried = false;

	for (unsigned int attempt = 0; attempt < 200; attempt++) {
		remaining = reserved_uid(1001);
		if (remaining >= 0) {
			queried = true;
			if (!remaining)
				break;
		}
		usleep(10000);
	}
	check(injected && reaped,
	      "inject pidfd_open failure while creator lifetime dies");
	check(queried && !remaining,
	      "pidfd failure reaps worker and releases VM reservation after owner death");
}
#endif

int main(void)
{
	int ready[2], status, image;
	int pidfd_notify[2] = { -1, -1 }, pidfd_proceed[2] = { -1, -1 };
	int overlap_notify[2] = { -1, -1 }, overlap_proceed[2] = { -1, -1 };
	int callback_notify[2] = { -1, -1 }, callback_proceed[2] = { -1, -1 };
	int reaped_notify[2] = { -1, -1 };
	const char *test_case = runtime_test_case();
	bool case_m1 = !strcmp(test_case, "m1");
	bool case_m2 = !strcmp(test_case, "m2");
	bool case_oom = !strcmp(test_case, "oom");
	bool case_overlap_waitpid = !strcmp(test_case, "overlap-waitpid");
	bool case_overlap_failed = !strcmp(test_case, "overlap-failed");
	bool case_overlap = case_overlap_waitpid || case_overlap_failed;
	pid_t daemon;

	printf("vmmgrd runtime: selected case=%s\n", test_case);
	if (pipe(ready))
		return 1;
#ifdef CONFIG_SELFTEST
	if (pipe(pidfd_notify) || pipe(pidfd_proceed))
		return 1;
	if (case_overlap && (pipe(overlap_notify) || pipe(overlap_proceed) ||
				     pipe(callback_notify) || pipe(callback_proceed) ||
				     pipe(reaped_notify)))
		return 1;
#endif
	daemon = fork();
	if (!daemon) {
		char fd[24], notify_fd[24], proceed_fd[24];
		char *args[] = { "vmmgrd", "--allow-uid", "1001", "--allow-uid",
				 "1002", NULL, NULL, NULL, NULL, NULL, NULL, NULL };

		close(ready[0]);
#ifdef CONFIG_SELFTEST
		close(pidfd_notify[0]);
		close(pidfd_proceed[1]);
		if (case_overlap) {
			close(overlap_notify[0]);
			close(overlap_proceed[1]);
			snprintf(notify_fd, sizeof(notify_fd), "%d", overlap_notify[1]);
			snprintf(proceed_fd, sizeof(proceed_fd), "%d", overlap_proceed[0]);
			args[5] = "--test-guest-exit-gated";
			args[6] = notify_fd;
			args[7] = proceed_fd;
			char callback_notify_fd[24], callback_proceed_fd[24];

			close(callback_notify[0]);
			close(callback_proceed[1]);
				close(reaped_notify[0]);
			snprintf(callback_notify_fd, sizeof(callback_notify_fd), "%d",
				 callback_notify[1]);
			snprintf(callback_proceed_fd, sizeof(callback_proceed_fd), "%d",
				 callback_proceed[0]);
			args[8] = callback_notify_fd;
			args[9] = callback_proceed_fd;
				static char reaped_notify_fd[24];
				snprintf(reaped_notify_fd, sizeof(reaped_notify_fd), "%d",
					 reaped_notify[1]);
				args[10] = reaped_notify_fd;
		} else if (case_m1 || case_oom) {
			close(pidfd_notify[1]);
			close(pidfd_proceed[0]);
			if (case_oom)
				args[5] = "--test-run-oom-once";
		} else {
			snprintf(notify_fd, sizeof(notify_fd), "%d",
				 pidfd_notify[1]);
			snprintf(proceed_fd, sizeof(proceed_fd), "%d",
				 pidfd_proceed[0]);
			args[5] = "--test-pidfd-fail-once";
			args[6] = notify_fd;
			args[7] = proceed_fd;
		}
#else
		(void)case_overlap;
#endif
		snprintf(fd, sizeof(fd), "%d", ready[1]);
		setenv("ESYSMGR_STARTUP_FD", fd, 1);
		execv("/bin/vmmgrd", args);
		_exit(2);
	}
	close(ready[1]);
#ifdef CONFIG_SELFTEST
	close(pidfd_notify[1]);
	close(pidfd_proceed[0]);
	if (case_overlap) {
		close(overlap_notify[1]);
		close(overlap_proceed[0]);
		guest_exit_notify = overlap_notify[0];
		guest_exit_proceed = overlap_proceed[1];
		close(callback_notify[1]);
		close(callback_proceed[0]);
		close(reaped_notify[1]);
		guest_exit_callback_notify = callback_notify[0];
		guest_exit_callback_proceed = callback_proceed[1];
		guest_reaped_notify = reaped_notify[0];
	}
#endif
	struct pollfd p = { ready[0], POLLIN, 0 };
	char answer[3];
	bool started = daemon > 0 && poll(&p, 1, 15000) > 0 &&
		       read(ready[0], answer, 3) == 3 &&
		       !memcmp(answer, "OK\n", 3);

	check(started, "production daemon startup");
	close(ready[0]);
	image = memfd_create("guest", MFD_CLOEXEC);
	check(image >= 0 && write(image, vmmgr_guest_start,
				  vmmgr_guest_end - vmmgr_guest_start) ==
				    vmmgr_guest_end - vmmgr_guest_start,
	      "prepare real guest image descriptor");
	if (started && image >= 0 && case_overlap) {
		int bus = ipcbus_create();

		snprintf(life, sizeof(life), "/test/vmmgrd/overlap/%d", getpid());
		int member = bus >= 0 ? ipcbus_create_method(
			bus, life, "Lifetime", alive, NULL) : -1;

		guest_exit_stop_overlap(bus, image, case_overlap_waitpid);
		if (member >= 0)
			ipcbus_close(member);
		if (bus >= 0)
			ipcbus_destroy(bus);
		close(image);
		kill(daemon, SIGTERM);
		check(waitpid(daemon, &status, 0) == daemon && WIFEXITED(status) &&
			!WEXITSTATUS(status), "overlap daemon shuts down cleanly");
#ifdef CONFIG_SELFTEST
		if (pidfd_notify[0] >= 0)
			close(pidfd_notify[0]);
		if (pidfd_proceed[1] >= 0)
			close(pidfd_proceed[1]);
#endif
		printf("vmmgrd runtime: %u passed, %u failed\n", passed, failed);
		return failed ? 1 : 0;
	}
	if (started && image >= 0 && case_oom) {
		int bus = ipcbus_create();
		int event_sub = -1;
		bool diagnostic = false;
		ipcbus_result status_result = { 0 };

		snprintf(life, sizeof(life), "/test/vmmgrd/oom/%d", getpid());
		int member = bus >= 0 ? ipcbus_create_method(bus, life, "Lifetime",
								alive, NULL) : -1;
		int error = member >= 0 ? create(bus, image, life, "oom-create") : -1;
		check(!error && state(bus, "stopped"),
			"create VM before injected OOM transition");
		event_oom = false;
		event_oom_reason = false;
		event_oom_count = 0;
		event_error = 0;
		event_sub = bus >= 0 ? ipcbus_subscribe(bus, vm, "Events",
								 observe, NULL) : -1;
		check(!error && action(bus, "Start", "oom-transition") == 0,
			"start launches the worker before its run-page OOM report");
		for (unsigned int i = 0; i < 20 && !event_oom; i++)
			(void)ipcbus_poll(bus, 100);
		check(event_sub >= 0 && event_oom && event_oom_count == 1 &&
			event_oom_reason && event_error == ENOMEM &&
			!event_exit_diagnostic && !event_state_forbidden,
			"run-page ENOMEM emits one OOM fact without a duplicate state event");
		if (!ipcbus_read_property(bus, vm, "Status", &status_result)) {
			ipcbus_view last_error = ipcbus_view_get(status_result.value,
									 "last_error");
			int64_t error_number = 0;

			const char *state = ipcbus_view_string(
				ipcbus_view_get(status_result.value, "state"), NULL);

			diagnostic = state && !strcmp(state, "failed") &&
				ipcbus_view_type(last_error) == IPCBUS_TYPE_MAP &&
				!strcmp(ipcbus_view_string(ipcbus_view_get(last_error,"stage"),NULL),"worker") &&
				ipcbus_view_int(ipcbus_view_get(last_error, "errno"),
					       &error_number) && error_number == ENOMEM;
		}
		check(diagnostic, "Status retains authoritative OOM diagnostics");
		ipcbus_result_release(bus, &status_result);
		if (event_sub >= 0)
			ipcbus_close(event_sub);
		if (member >= 0)
			ipcbus_close(member);
		if (bus >= 0)
			ipcbus_destroy(bus);
		close(image);
		kill(daemon, SIGTERM);
		check(waitpid(daemon, &status, 0) == daemon && WIFEXITED(status) &&
			!WEXITSTATUS(status), "OOM test daemon shuts down cleanly");
#ifdef CONFIG_SELFTEST
		close(pidfd_notify[0]);
		close(pidfd_proceed[1]);
#endif
		printf("vmmgrd runtime: %u passed, %u failed\n", passed, failed);
		return failed ? 1 : 0;
	}
	if (started && image >= 0 && (case_m1 || case_m2)) {
		if (case_m2) {
#ifdef CONFIG_SELFTEST
			pidfd_failure_owner_death(image, pidfd_notify[0],
						 pidfd_proceed[1]);
#else
			check(false, "pidfd failure injection requires CONFIG_SELFTEST");
#endif
			churn_client(image, 1001, 999);
		} else
			for (unsigned int i = 0; i < 20; i++) {
				churn_client(image, 1001, i);
				churn_client(image, 1002, i);
			}
		if (case_m1) {
			churn_client(image, 1001, 20);
			churn_client(image, 1002, 20);
		}
		if (image >= 0)
			close(image);
		if (daemon > 0) {
			kill(daemon, SIGTERM);
			bool clean = waitpid(daemon, &status, 0) == daemon &&
				     WIFEXITED(status) && !WEXITSTATUS(status);
			check(clean, "daemon shuts down cleanly after isolated case");
		}
#ifdef CONFIG_SELFTEST
		close(pidfd_notify[0]);
		close(pidfd_proceed[1]);
#endif
		printf("vmmgrd runtime: %u passed, %u failed\n", passed, failed);
		return failed ? 1 : 0;
	}
	if (started && image >= 0) {
#ifdef CONFIG_SELFTEST
		pidfd_failure_owner_death(image, pidfd_notify[0],
					 pidfd_proceed[1]);
#endif
		churn_client(image, 1001, 999);
		churn_client(image, 1001, 20);
		churn_client(image, 1002, 20);
		for (unsigned int i = 0; i < 20; i++) {
			churn_client(image, 1001, i);
			churn_client(image, 1002, i);
		}
	}
	int bus = ipcbus_create();

	snprintf(life, sizeof(life), "/test/vmmgrd/runtime/%d", getpid());
	int member = ipcbus_create_method(bus, life, "Lifetime", alive, NULL);

	int error = started ? create(bus, image, life, "create-1") : -ENOTSUP;

	printf("vmmgrd runtime: Create status=%d\n", error);
	check(!error && state(bus, "stopped"),
	      "create commits real VM stopped");
	uint64_t original = instance;

	check(!error && !create(bus, image, life, "create-1") &&
		      instance == original && reserved(bus) == 1,
	      "repeated Create returns one VM and one reservation");
	int other_image = memfd_create("other", MFD_CLOEXEC);

	if (other_image >= 0)
		write(other_image, vmmgr_guest_start,
		      vmmgr_guest_end - vmmgr_guest_start);
	check(!error && create(bus, other_image, life, "create-1") == -EEXIST,
	      "request identity cannot be reused with a different image");
	if (other_image >= 0)
		close(other_image);
	const unsigned int invalid_instruction = 0;

	check(!error && pwrite(image, &invalid_instruction, 4, 0) == 4,
	      "mutate original source after immutable capture");
	if (!error)
		failed_operation(bus);
	if (!error)
		denied(1003, image);
	check(!error && !action(bus, "Console", "console-1") && serial >= 0,
	      "console returns only a data stream");
	struct pollfd console = { serial, POLLIN, 0 };

	check(!error && poll(&console, 1, 0) == 0,
	      "created VM does not execute before Start");
	event_running = false;
	event_state_forbidden = false;
	event_payload_valid = false;
	event_oom = event_lost = event_resynced = false;
	event_exit_diagnostic = event_sequence_gap = false;
	event_error = 0;
	event_sequence = event_last_sequence = event_time = 0;
	int event_sub = ipcbus_subscribe(bus, vm, "Events", observe, NULL);

	check(event_sub >= 0, "owner subscribes to VM state events");
	check(!error && !action(bus, "Start", "start-1") &&
		      state(bus, "running"),
	      "start boots the native VM");
	(void)ipcbus_poll(bus, 100);
	check(event_sub >= 0 && !event_running && !event_state_forbidden,
		"starting a VM leaves state changes to the Status watch");
	check(!error && text("VMMGR_GUEST_READY\n"),
	      "guest executes and writes console");
	check(!error && write(serial, "z", 1) == 1 && text("z"),
	      "console input reaches guest and echoes");
	check(!error && !action(bus, "Stop", "stop-1") && state(bus, "stopped"),
	      "stop drains the kernel VM");
	char byte;

	check(!error && read(serial, &byte, 1) == 0,
	      "stopped console reaches EOF");
	if (serial >= 0) {
		close(serial);
		serial = -1;
	}
	check(!error && !action(bus, "Console", "console-2") &&
		      !action(bus, "Start", "start-2") &&
		      text("VMMGR_GUEST_READY\n"),
	      "start after stop cold boots retained snapshot");
	stopped = false;
	event_stopped = false;
	int sub = ipcbus_watch_property(bus, vm, "Status", observe, NULL);

	check(!error && write(serial, "q", 1) == 1 && text("q"),
	      "guest requests PSCI shutdown");
	while (!stopped || !event_stopped) {
		if (ipcbus_poll(bus, 15000) <= 0)
			break;
	}
	check(sub >= 0 && stopped && state(bus, "stopped"),
	      "guest shutdown updates authoritative Status");
	check(event_sub >= 0 && event_stopped,
		"guest shutdown broadcasts a discrete guest-exit fact");
	check(event_exit_diagnostic,
		"guest-exit detail identifies the authoritative shutdown reason");
	check(event_payload_valid && event_sequence && event_time,
		"VM events carry bounded ordering metadata");
	check(!event_sequence_gap,
		"VM event sequence is strictly monotonic");
	{
		ipcbus_message lost = { .type = IPCBUS_MSG_LOST, .lost = 1 };

		event_lost = event_resynced = false;
		observe(bus, event_sub, &lost, NULL);
		check(event_lost && event_resynced,
			"LOST causes a reread of authoritative VM Status");
	}
	{
		ipcbus_result status = { 0 };
		ipcbus_view last_exit;
		bool diagnostic = false;

		if (!ipcbus_read_property(bus, vm, "Status", &status)) {
			last_exit = ipcbus_view_get(status.value, "last_exit");
			diagnostic = ipcbus_view_type(last_exit) == IPCBUS_TYPE_MAP &&
				ipcbus_view_string(ipcbus_view_get(last_exit, "kind"),
							  NULL) != NULL &&
				ipcbus_view_string(ipcbus_view_get(last_exit, "reason"),
							  NULL) != NULL;
		}
		check(diagnostic, "Status retains last_exit diagnostics after guest exit");
		ipcbus_result_release(bus, &status);
	}
	if (sub >= 0)
		ipcbus_close(sub);
	if (serial >= 0) {
		close(serial);
		serial = -1;
	}
	check(!action(bus, "Console", "console-3") &&
		      !action(bus, "Start", "start-3") &&
		      text("VMMGR_GUEST_READY\n"),
	      "cold restart after natural shutdown");
	event_removed = false;
	check(!error && !action(bus, "Destroy", "destroy-1"),
	      "destroy drains all resources");
	while (!event_removed) {
		if (ipcbus_poll(bus, 15000) <= 0)
			break;
	}
	check(event_sub >= 0 && event_removed,
	      "destroy broadcasts VM removal");
	check(event_destroyed && event_destroyed_committed,
		"VM removal commits destroyed before broadcasting");
	if (event_sub >= 0)
		ipcbus_close(event_sub);
	check(!error && reserved(bus) == 0,
	      "destroy releases admission exactly once");
	check(!error && !action(bus, "Destroy", "destroy-again"),
	      "retained tombstone keeps Destroy idempotent");
	bool operation_expired = false, tombstone_expired = false;
	int op_watch = ipcbus_watch_property(bus, operation, "Status", expired,
					     &operation_expired);
	int vm_watch = ipcbus_watch_property(bus, vm, "Status", expired,
					     &tombstone_expired);
	if (serial >= 0)
		close(serial);
	if (!error) {
		pwrite(image, vmmgr_guest_start,
		       vmmgr_guest_end - vmmgr_guest_start, 0);
		client_death(image, true);
		client_death(image, false);
	} else {
		check(false, "closing creator lifetime reclaims a running VM");
		check(false, "client process death reclaims a running VM");
		check(false, "uid and permission boundaries");
	}
	while ((!operation_expired || !tombstone_expired) &&
	       ipcbus_poll(bus, 65000) > 0) {
	}
	check(op_watch >= 0 && operation_expired,
	      "idle operation expires without another request");
	check(vm_watch >= 0 && tombstone_expired,
	      "idle destroyed tombstone expires without another request");
	if (op_watch >= 0)
		ipcbus_close(op_watch);
	if (vm_watch >= 0)
		ipcbus_close(vm_watch);
	if (member >= 0)
		ipcbus_close(member);
	if (image >= 0)
		close(image);
	ipcbus_destroy(bus);
	if (daemon > 0) {
		kill(daemon, started ? SIGTERM : SIGKILL);
		check(waitpid(daemon, &status, 0) == daemon &&
			      WIFEXITED(status) && !WEXITSTATUS(status),
		      "daemon shuts down cleanly");
	}
#ifdef CONFIG_SELFTEST
	close(pidfd_notify[0]);
	close(pidfd_proceed[1]);
#endif
	printf("vmmgrd runtime: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
