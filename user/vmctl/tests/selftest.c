// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../vmctl.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <ipcbus.h>

#define SERVICE "/vmctl-selftest"

static unsigned int passed, failed;
static volatile sig_atomic_t server_stop;
static int server_mode = 'c';
static int server_status = -1;
static int server_operation = -1;
static uint64_t server_due;
static uint64_t server_revision = 1;
static uint64_t server_status_epoch = 7;
static uint64_t server_status_instance = 1;
static uint64_t server_operation_epoch = 7;
static uint64_t server_operation_instance = 1;
static unsigned int server_operation_calls;
static char server_target[16];

static void set_status(const char *state);
static void set_operation(const char *state, int error);

static uint64_t monotonic_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void check(bool condition, const char *name)
{
	if (condition)
		passed++;
	else {
		failed++;
		fprintf(stderr, "vmctl selftest: FAIL: %s\n", name);
	}
}

static void stop_server(int signal_number)
{
	(void)signal_number;
	server_stop = 1;
}

static int reply_map(ipcbus_call *call, ipcbus_value *value)
{
	int error = ipcbus_reply(call, 0, value) < 0 ? errno : 0;

	ipcbus_value_free(value);
	return error ? -error : 0;
}

static int list_method(int bus, ipcbus_call *call,
			      const ipcbus_message *message, void *data)
{
	ipcbus_value *value = ipcbus_value_map();
	ipcbus_value *items = ipcbus_value_array();
	ipcbus_value *item = ipcbus_value_map();
	(void)bus;
	(void)message;
	(void)data;
	if (!value || !items || !item)
		goto oom;
	ipcbus_value_set(item, "path", ipcbus_value_string(SERVICE "/vms/1"));
	ipcbus_value_set(item, "instance", ipcbus_value_int(1));
	ipcbus_value_append(items, item);
	ipcbus_value_set(value, "items", items);
	ipcbus_value_set(value, "next", ipcbus_value_null());
	ipcbus_value_set(value, "epoch", ipcbus_value_int(7));
	ipcbus_value_set(value, "revision", ipcbus_value_int(1));
	return reply_map(call, value);
oom:
	ipcbus_value_free(value);
	ipcbus_value_free(items);
	ipcbus_value_free(item);
	return -ENOMEM;
}

static int create_method(int bus, ipcbus_call *call,
				const ipcbus_message *message, void *data)
{
	ipcbus_value *value = ipcbus_value_map();
	ipcbus_view images = ipcbus_view_get(message->value, "images");
	(void)bus;
	(void)data;
	if (ipcbus_view_fd(ipcbus_view_get(images, "kernel")) < 0)
		return -EINVAL;
	if (!value)
		return -ENOMEM;
	ipcbus_value_set(value, "vm", ipcbus_value_string(SERVICE "/vms/1"));
	ipcbus_value_set(value, "epoch", ipcbus_value_int(7));
	ipcbus_value_set(value, "instance", ipcbus_value_int(1));
	ipcbus_value_set(value, "operation",
			ipcbus_value_string(SERVICE "/operations/1"));
	return reply_map(call, value);
}

static int operation_method(int bus, ipcbus_call *call,
				    const ipcbus_message *message, void *data)
{
	ipcbus_value *value = ipcbus_value_map();
	const char *method = data;
	(void)bus;
	if (!value)
		return -ENOMEM;
	(void)message;
	server_operation_calls++;
	server_status_epoch = 7;
	server_status_instance = 1;
	server_operation_epoch = 7;
	server_operation_instance = 1;
	if (!strcmp(method, "Start"))
		strcpy(server_target, "running");
	else
		strcpy(server_target, "stopped");
	/* Every non-immediate mode starts away from the target and publishes the
	 * terminal state only after the method has answered. */
	if (!strcmp(method, "Start"))
		set_status("stopped");
	else
		set_status("running");
	set_operation("pending", 0);
	server_due = 0;
	if (server_mode == 'c') {
		server_revision++;
		set_status(server_target);
		set_operation("committed", 0);
	} else if (server_mode == 'd' || server_mode == 'f' ||
		   server_mode == 'g' || server_mode == 'l' ||
		   server_mode == 'r' || server_mode == 'o') {
		server_due = monotonic_ms() + 80;
	} else if (server_mode == 'w') {
		/* The client deadline must include the method reply itself. */
		(void)usleep(300000);
	}
	ipcbus_value_set(value, "epoch", ipcbus_value_int(7));
	ipcbus_value_set(value, "instance", ipcbus_value_int(1));
	ipcbus_value_set(value, "operation",
			ipcbus_value_string(SERVICE "/operations/1"));
	return reply_map(call, value);
}

static int console_method(int bus, ipcbus_call *call,
				  const ipcbus_message *message, void *data)
{
	ipcbus_value *value = ipcbus_value_map();
	static const size_t payload_size = 16384;
	static char payload[16384];
	int sockets[2];
	(void)bus;
	(void)message;
	(void)data;
	if (!value || socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) < 0) {
		ipcbus_value_free(value);
		return -errno;
	}
	for (size_t offset = 0; offset < payload_size; offset++)
		payload[offset] = (char)(offset * 31U);
	for (size_t offset = 0; offset < payload_size;) {
		ssize_t written = write(sockets[1], payload + offset, payload_size - offset);
		if (written <= 0)
			break;
		offset += (size_t)written;
	}
	close(sockets[1]);
	ipcbus_value_set(value, "stream", ipcbus_value_fd(sockets[0]));
	if (ipcbus_reply(call, 0, value) < 0) {
		int error = errno;
		close(sockets[0]);
		ipcbus_value_free(value);
		return -error;
	}
	ipcbus_value_free(value);
	close(sockets[0]);
	return 0;
}

static void set_status(const char *state)
{
	ipcbus_value *value = ipcbus_value_map();

	ipcbus_value_set(value, "epoch",
			ipcbus_value_int((int64_t)server_status_epoch));
	ipcbus_value_set(value, "instance",
			ipcbus_value_int((int64_t)server_status_instance));
	ipcbus_value_set(value, "revision",
			ipcbus_value_int((int64_t)server_revision));
	ipcbus_value_set(value, "state", ipcbus_value_string(state));
	ipcbus_value_set(value, "desired", ipcbus_value_string(state));
	ipcbus_value_set(value, "active_operation", ipcbus_value_null());
	ipcbus_value_set(value, "last_exit", ipcbus_value_null());
	ipcbus_value_set(value, "last_error", ipcbus_value_null());
	(void)ipcbus_property_set(server_status, value);
	ipcbus_value_free(value);
}

static void set_operation(const char *state, int error)
{
	ipcbus_value *value = ipcbus_value_map();
	ipcbus_value *failure = ipcbus_value_map();

	ipcbus_value_set(value, "epoch",
			ipcbus_value_int((int64_t)server_operation_epoch));
	ipcbus_value_set(value, "instance",
			ipcbus_value_int((int64_t)server_operation_instance));
	ipcbus_value_set(value, "revision", ipcbus_value_int(2));
	ipcbus_value_set(value, "method_calls",
				ipcbus_value_int((int64_t)server_operation_calls));
	ipcbus_value_set(value, "state", ipcbus_value_string(state));
	ipcbus_value_set(value, "result", ipcbus_value_null());
	if (error) {
		ipcbus_value_set(failure, "stage", ipcbus_value_string("Start"));
		ipcbus_value_set(failure, "errno", ipcbus_value_int(error));
		ipcbus_value_set(failure, "message",
				ipcbus_value_string("VM operation failed"));
		ipcbus_value_set(value, "error", failure);
	} else {
		ipcbus_value_free(failure);
		ipcbus_value_set(value, "error", ipcbus_value_null());
	}
	(void)ipcbus_property_set(server_operation, value);
	ipcbus_value_free(value);
}

static void progress_server(void)
{
	if (server_due && monotonic_ms() >= server_due) {
		server_due = 0;
		if (server_mode == 'g') {
			if (server_status >= 0) {
				ipcbus_close(server_status);
				server_status = -1;
			}
		} else if (server_mode == 'f') {
			set_operation("cancelled", ECANCELED);
		} else if (server_mode == 'l' || server_mode == 'r' ||
			   server_mode == 'o') {
			/* Overflow the watcher queue before publishing the authoritative
			 * terminal value.  vmctl must reread Status after LOST. */
			for (unsigned int i = 0; i < 400; i++)
				set_status("transitioning");
			server_revision++;
			if (server_mode == 'r')
				server_status_instance = 2;
			else if (server_mode == 'o') {
				server_operation_instance = 2;
				/* Keep the VM away from its target so completion cannot bypass
				 * the operation identity check. */
				set_operation("committed", 0);
				return;
			}
			set_status(server_target);
			set_operation("committed", 0);
		} else {
			server_revision++;
			set_status(server_target);
			set_operation("committed", 0);
		}
	}
}

static void server_loop(int ready, int stop)
{
	struct sigaction action = { .sa_handler = stop_server };
	int bus = ipcbus_create();
	ipcbus_value *info;
	ipcbus_value *status;
	int handles[8], count = 0, status_handle;

	sigemptyset(&action.sa_mask);
	sigaction(SIGTERM, &action, NULL);
	sigaction(SIGINT, &action, NULL);
	if (bus < 0)
		_exit(2);
	(void)fcntl(stop, F_SETFL, O_NONBLOCK);
	(void)ipcbus_set_mode(bus, 0777);
	handles[count++] = ipcbus_create_method(bus, SERVICE, "List",
						list_method, NULL);
	handles[count++] = ipcbus_create_method(bus, SERVICE, "Create",
						create_method, NULL);
		handles[count++] = ipcbus_create_property(bus, SERVICE, "Info",
						IPCBUS_PROP_READONLY, NULL, NULL, NULL);
		info = ipcbus_value_map();
		ipcbus_value_set(info, "version", ipcbus_value_int(1));
		ipcbus_value_set(info, "epoch", ipcbus_value_int(7));
		ipcbus_value_set(info, "platform_generation", ipcbus_value_int(3));
		ipcbus_value_set(info, "ready", ipcbus_value_bool(true));
		ipcbus_value_set(info, "features", ipcbus_value_array());
	(void)ipcbus_property_set(handles[2], info);
		ipcbus_value_free(info);
	status_handle = ipcbus_create_property(bus, SERVICE "/vms/1", "Status",
				IPCBUS_PROP_READONLY, NULL, NULL, NULL);
		status = ipcbus_value_map();
		ipcbus_value_set(status, "epoch", ipcbus_value_int(7));
		ipcbus_value_set(status, "instance", ipcbus_value_int(1));
		ipcbus_value_set(status, "revision", ipcbus_value_int(1));
		ipcbus_value_set(status, "state", ipcbus_value_string("stopped"));
		(void)ipcbus_property_set(status_handle, status);
		ipcbus_value_free(status);
	server_status = status_handle;
	handles[count++] = status_handle;
	server_operation = ipcbus_create_property(bus,
			SERVICE "/operations/1", "Status", IPCBUS_PROP_READONLY,
			NULL, NULL, NULL);
	set_operation("pending", 0);
	handles[count++] = server_operation;
		handles[count++] = ipcbus_create_method(bus, SERVICE "/vms/1",
						"Start", operation_method, "Start");
		handles[count++] = ipcbus_create_method(bus, SERVICE "/vms/1",
						"Stop", operation_method, "Stop");
		handles[count++] = ipcbus_create_method(bus, SERVICE "/vms/1",
						"Console", console_method, NULL);
		(void)!write(ready, "x", 1);
		close(ready);
		while (!server_stop) {
			char mode = 0;

			if (read(stop, &mode, 1) == 1 &&
			    (mode == 'c' || mode == 'd' || mode == 't' ||
			     mode == 'f' || mode == 'g' || mode == 'l' ||
			     mode == 'o' || mode == 'r' || mode == 'w')) {
				server_mode = mode;
				if (mode == 'c') {
					server_status_epoch = 7;
					server_status_instance = 1;
					server_operation_epoch = 7;
					server_operation_instance = 1;
					server_revision = 1;
					set_status("stopped");
					set_operation("pending", 0);
				}
			}
			if (ipcbus_poll(bus, 25) < 0 && errno != EINTR)
				break;
			progress_server();
		}
		close(stop);
		for (int i = 0; i < count; i++)
			if (handles[i] >= 0)
				ipcbus_close(handles[i]);
		ipcbus_destroy(bus);
		_exit(0);
}

static int start_server(int *stop)
{
	int ready[2], control[2];
	pid_t pid;
	char byte;

	if (pipe(ready) < 0 || pipe(control) < 0)
		return -1;
	pid = fork();
	if (pid < 0)
		return -1;
	if (!pid) {
		close(ready[0]);
		close(control[1]);
		server_loop(ready[1], control[0]);
	}
	close(ready[1]);
	close(control[0]);
	if (read(ready[0], &byte, 1) != 1) {
		kill(pid, SIGTERM);
		close(ready[0]);
		close(control[1]);
		waitpid(pid, NULL, 0);
		return -1;
	}
	close(ready[0]);
	*stop = control[1];
	return pid;
}

static void choose_mode(int control, char mode)
{
	(void)!write(control, &mode, 1);
	/* Let the server consume the mode before the next method call. */
	(void)usleep(100000);
}

static bool read_operation_status(struct vmctl_context *context,
					  int64_t *instance, int64_t *method_calls)
{
	ipcbus_result result;
	int64_t value;
	bool valid;

	if (ipcbus_read_property(context->bus, SERVICE "/operations/1", "Status",
					&result) < 0)
		return false;
	valid = ipcbus_view_int(ipcbus_view_get(result.value, "instance"),
					&value);
	if (valid && instance)
		*instance = value;
	valid = valid && ipcbus_view_int(ipcbus_view_get(result.value,
								"method_calls"), &value);
	if (valid && method_calls)
		*method_calls = value;
	ipcbus_result_release(context->bus, &result);
	return valid;
}

static bool diagnostic_result(struct vmctl_context *context, int argc,
				      char **argv, int expected,
				      const char *needle)
{
	int pipefd[2], saved, result;
	char output[256] = { 0 };
	ssize_t length;

	if (pipe(pipefd) < 0)
		return false;
	saved = dup(STDERR_FILENO);
	if (saved < 0 || dup2(pipefd[1], STDERR_FILENO) < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		return false;
	}
	close(pipefd[1]);
	result = vmctl_dispatch(context, argc, argv);
	fflush(stderr);
	(void)dup2(saved, STDERR_FILENO);
	close(saved);
	length = read(pipefd[0], output, sizeof(output) - 1);
	close(pipefd[0]);
	if (length < 0)
		return false;
	output[length] = 0;
	return result == expected && strstr(output, needle) != NULL;
}

static bool diagnostic(struct vmctl_context *context, int argc, char **argv,
			       const char *needle)
{
	return diagnostic_result(context, argc, argv, 2, needle);
}

static int dispatch_capture(struct vmctl_context *context, int argc, char **argv,
				    char *output, size_t size, uint64_t *elapsed)
{
	int pipefd[2], saved, result;
	uint64_t start;
	ssize_t length;

	if (pipe(pipefd) < 0)
		return 1;
	saved = dup(STDOUT_FILENO);
	if (saved < 0 || dup2(pipefd[1], STDOUT_FILENO) < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		return 1;
	}
	close(pipefd[1]);
	start = monotonic_ms();
	result = vmctl_dispatch(context, argc, argv);
	fflush(stdout);
	if (elapsed)
		*elapsed = monotonic_ms() - start;
	(void)dup2(saved, STDOUT_FILENO);
	close(saved);
	length = read(pipefd[0], output, size ? size - 1 : 0);
	close(pipefd[0]);
	if (length < 0)
		return 1;
	if (size)
		output[length] = 0;
	return result;
}

static bool zero_hold_rejected(struct vmctl_context *context,
				       const char *image)
{
	char *arguments[] = { "create", "guest", (char *)image,
				      "--hold-ms", "0" };
	pid_t child = fork();

	if (child < 0)
		return false;
	if (!child) {
		struct vmctl_context child_context = *context;
		int child_bus = ipcbus_create();
		int result;

		if (child_bus < 0)
			_exit(1);
		child_context.bus = child_bus;
		result = vmctl_dispatch(&child_context, 5, arguments);
		ipcbus_destroy(child_bus);
		_exit(result);
	}
	for (unsigned int i = 0; i < 20; i++) {
		int status;

		if (waitpid(child, &status, WNOHANG) == child)
			return WIFEXITED(status) && WEXITSTATUS(status) == 2;
		(void)usleep(10000);
	}
	kill(child, SIGTERM);
	waitpid(child, NULL, 0);
	return false;
}

int main(void)
{
	struct vmctl_context context = {
		.service = SERVICE,
		.timeout_ms = 1000,
	};
	char image[] = "/tmp/vmctl-image-XXXXXX";
	char *list[] = { "list" };
	char *create[] = { "create", "guest", image, "--memory", "2M",
			   "--hold-ms", "100" };
	char *console[] = { "console", "1" };
	int image_fd, stop_fd, server, input[2], output[2], saved_stdin, saved_stdout;
	int child_status;
	pid_t creator;

	server = start_server(&stop_fd);
	check(server > 0, "start fake vmmgrd");
	if (server <= 0)
		return 1;
	context.bus = ipcbus_create();
	check(context.bus >= 0, "open client bus");
	image_fd = mkstemp(image);
	check(image_fd >= 0 && write(image_fd, "kernel", 6) == 6,
		  "create kernel image");
	close(image_fd);
	check(vmctl_dispatch(&context, 1, list) == 0, "list VM");
	check(vmctl_dispatch(&context, 2,
			(char *[]){ "list", "extra" }) == 2,
		  "reject list operands");
	creator = fork();
	if (!creator) {
		int child_bus = ipcbus_create();
		int child_result;

		context.bus = child_bus;
		child_result = vmctl_dispatch(&context, 7, create);
		ipcbus_destroy(child_bus);
		_exit(child_result);
	}
	check(creator > 0, "start creator client");
	if (creator > 0) {
		waitpid(creator, &child_status, 0);
		check(WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0,
		      "create VM while holding owner lease");
	}
	choose_mode(stop_fd, 't');
	check(vmctl_dispatch(&context, 4,
			(char *[]){ "start", "1", "--timeout", "10" }) ==
		  VMCTL_EXIT_TIMEOUT, "start timeout has a distinct exit code");
	check(diagnostic_result(&context, 4,
			(char *[]){ "start", "1", "--timeout", "10" },
			VMCTL_EXIT_TIMEOUT, "timed out"),
		  "timeout reports its fixed exit code and diagnostic");
	choose_mode(stop_fd, 'd');
	{
		char output[128];
		uint64_t elapsed;
		int result = dispatch_capture(&context, 4,
			(char *[]){ "start", "1", "--timeout", "200" },
			output, sizeof(output), &elapsed);

		check(result == 0 && elapsed >= 50 &&
		      strstr(output, SERVICE "/operations/1") != NULL,
		      "start waits for a delayed running state before printing");
	}
	choose_mode(stop_fd, 'f');
	check(vmctl_dispatch(&context, 4,
			(char *[]){ "start", "1", "--timeout", "300" }) ==
		  VMCTL_EXIT_FAILED, "start failure has a distinct exit code");
	choose_mode(stop_fd, 'd');
	{
		char output[128];
		uint64_t elapsed;
		int result = dispatch_capture(&context, 4,
			(char *[]){ "stop", SERVICE "/vms/1", "--timeout", "200" },
			output, sizeof(output), &elapsed);

		check(result == 0 && elapsed >= 50 &&
		      strstr(output, SERVICE "/operations/1") != NULL,
		      "stop waits for a delayed stopped state on a full path");
	}
	choose_mode(stop_fd, 'l');
	{
		char output[128];
		uint64_t elapsed;
		int result = dispatch_capture(&context, 4,
			(char *[]){ "start", "1", "--timeout", "300" },
			output, sizeof(output), &elapsed);

		check(result == 0 && elapsed >= 50 &&
		      strstr(output, SERVICE "/operations/1") != NULL,
		      "LOST property events resynchronize to authoritative Status");
	}
	choose_mode(stop_fd, 'r');
	check(vmctl_dispatch(&context, 4,
			(char *[]){ "start", "1", "--timeout", "300" }) ==
		  VMCTL_EXIT_GONE,
		  "LOST replacement VM identity is not accepted as success");
	choose_mode(stop_fd, 'c');
	{
		int64_t before_calls, after_calls, after_instance;
		bool before = read_operation_status(&context, NULL, &before_calls);
		int result;
		bool after;

		choose_mode(stop_fd, 'o');
		result = vmctl_dispatch(&context, 4,
				(char *[]){ "start", "1", "--timeout", "300" });
		after = read_operation_status(&context, &after_instance,
						&after_calls);
		check(before && after && result == VMCTL_EXIT_GONE &&
			      after_instance == 2 && after_calls > before_calls,
			      "LOST replacement operation identity runs Start and rejects success");
	}
	choose_mode(stop_fd, 'c');
	choose_mode(stop_fd, 'w');
	{
		char output[128];
		uint64_t elapsed;
		int result = dispatch_capture(&context, 4,
			(char *[]){ "start", "1", "--timeout", "20" },
			output, sizeof(output), &elapsed);

		check(result == VMCTL_EXIT_TIMEOUT && elapsed < 200,
		      "method reply is bounded by the whole command deadline");
		(void)usleep(350000);
	}
	choose_mode(stop_fd, 'g');
	check(vmctl_dispatch(&context, 4,
			(char *[]){ "start", "1", "--timeout", "200" }) ==
		  VMCTL_EXIT_GONE, "VM HANGUP during wait has a distinct exit code");
	check(vmctl_dispatch(&context, 2, (char *[]){ "start", "99" }) ==
		  VMCTL_EXIT_GONE,
		  "reject unknown start VM");
	check(vmctl_dispatch(&context, 2, (char *[]){ "stop", "99" }) ==
		  VMCTL_EXIT_GONE,
		  "reject unknown stop VM");
	check(vmctl_dispatch(&context, 7,
			(char *[]){ "create", "guest", image, "--cpus", "2",
				"--cmdline", "console=tty" }) == 0,
		  "create accepts cpus and cmdline options after operands");
	check(vmctl_dispatch(&context, 5,
			(char *[]){ "create", "guest", image, "--serial", "ns16550" }) == 0,
		  "create accepts ns16550 serial option after operands");
	check(vmctl_dispatch(&context, 5,
			(char *[]){ "create", "guest", image, "--serial", "pl011" }) == 0,
		  "create accepts pl011 serial option after operands");
	check(vmctl_dispatch(&context, 4,
			(char *[]){ "create", "guest", image, "--console" }) == 0,
		  "create accepts console option after operands");
	check(vmctl_dispatch(&context, 5,
			(char *[]){ "create", "guest", image, "--hold-ms", "1" }) == 0,
		  "create accepts bounded hold option after operands");
	check(zero_hold_rejected(&context, image),
	      "create rejects an unbounded zero hold-ms");
	{
		char *indefinite[] = { "create", "guest", image, "--hold" };
		pid_t holder = fork();

		if (!holder) {
			int child_bus = ipcbus_create();
			int child_result;

			context.bus = child_bus;
			child_result = vmctl_dispatch(&context, 4, indefinite);
			ipcbus_destroy(child_bus);
			_exit(child_result);
		}
		if (holder > 0) {
			usleep(20000);
			kill(holder, SIGTERM);
			waitpid(holder, &child_status, 0);
		}
		check(holder > 0 && WIFEXITED(child_status) &&
			WEXITSTATUS(child_status) == 0,
			"create accepts indefinite hold option after operands");
	}
	check(diagnostic(&context, 4,
			(char *[]){ "create", "guest", image, "--memory" },
			"--memory requires a value"),
		  "create diagnoses missing option values");
	check(diagnostic(&context, 5,
			(char *[]){ "create", "guest", image, "--bogus", "1" },
			"unknown create option --bogus"),
		  "create diagnoses unknown options");
	choose_mode(stop_fd, 'g');
	check(vmctl_dispatch(&context, 4,
			(char *[]){ "start", "1", "--timeout", "100" }) ==
		  VMCTL_EXIT_GONE, "missing VM has a distinct exit code");
	check(pipe(input) == 0 && pipe(output) == 0 && write(input[1], "", 0) == 0,
		  "prepare console input");
	close(input[1]);
	saved_stdin = dup(STDIN_FILENO);
	saved_stdout = dup(STDOUT_FILENO);
	dup2(input[0], STDIN_FILENO);
	dup2(output[1], STDOUT_FILENO);
	check(vmctl_dispatch(&context, 2, console) == 0, "attach console");
	dup2(saved_stdin, STDIN_FILENO);
	dup2(saved_stdout, STDOUT_FILENO);
	close(saved_stdin);
	close(saved_stdout);
	close(input[0]);
	close(output[1]);
	{
		static char payload[16384];
		size_t length = 0;
		ssize_t got;
		while (length < sizeof(payload) &&
		       (got = read(output[0], payload + length,
			       sizeof(payload) - length)) > 0)
			length += (size_t)got;
		check(length == sizeof(payload) && payload[0] == 0 &&
		      payload[1] == 31 && payload[sizeof(payload) - 1] ==
			(char)((sizeof(payload) - 1U) * 31U),
		      "console relay preserves large short-write payloads");
	}
	close(output[0]);
	context.json = true;
	check(vmctl_dispatch(&context, 2, console) == 2,
		  "reject JSON console output");
	context.json = false;
	check(vmctl_dispatch(&context, 1, (char *[]){ "create" }) == 2,
		  "reject incomplete create");
	check(vmctl_dispatch(&context, 1, (char *[]){ "unknown" }) == 2,
		  "reject unknown command");
	check(vmctl_dispatch(&context, 2,
			(char *[]){ "start", "/other-service/vms/1" }) == 2,
		  "reject an invalid VM path as syntax");
	check(vmctl_dispatch(&context, 1, (char *[]){ "start", }) == 2,
		  "reject missing command argument");
	ipcbus_destroy(context.bus);
	unlink(image);
	close(stop_fd);
	kill(server, SIGTERM);
	waitpid(server, NULL, 0);
	printf("vmctl self test: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
