// SPDX-License-Identifier: LGPL-3.0-or-later
#include "vmctl.h"
#include "../busctl/busctl.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <ipcbus.h>

#define VMCTL_MIB UINT64_C(1048576)
#define VMCTL_MAX_MEMORY (UINT64_C(128) * VMCTL_MIB)
#define VMCTL_MIN_MEMORY (UINT64_C(2) * VMCTL_MIB)

static volatile sig_atomic_t hold_done;
static unsigned int request_serial;

static void hold_signal(int signal_number)
{
	(void)signal_number;
	hold_done = 1;
}

static int fail(const char *what, int error)
{
	fprintf(stderr, "vmctl: %s: %s\n", what, strerror(error));
	return 1;
}

static int invalid(const char *what)
{
	fprintf(stderr, "vmctl: %s\n", what);
	return 2;
}

static int invalid_option(const char *option, const char *reason)
{
	fprintf(stderr, "vmctl: %s %s\n", option, reason);
	return 2;
}

static bool parse_u64(const char *text, uint64_t *value)
{
	char *end;
	unsigned long long parsed;

	if (!text || !*text || *text == '-')
		return false;
	errno = 0;
	parsed = strtoull(text, &end, 0);
	if (errno || *end)
		return false;
	*value = parsed;
	return true;
}

static bool parse_size(const char *text, uint64_t *value)
{
	char *end;
	uint64_t number, multiplier = 1;

	if (!text || !*text || *text == '-')
		return false;
	errno = 0;
	number = strtoull(text, &end, 0);
	if (errno || end == text)
		return false;
	if (*end) {
		if (end[1])
			return false;
		switch (*end) {
		case 'k':
		case 'K':
			multiplier = UINT64_C(1024);
			break;
		case 'm':
		case 'M':
			multiplier = UINT64_C(1024) * 1024;
			break;
		case 'g':
		case 'G':
			multiplier = UINT64_C(1024) * 1024 * 1024;
			break;
		default: return false;
		}
	}
	if (multiplier != 1 && number > UINT64_MAX / multiplier)
		return false;
	*value = number * multiplier;
	return true;
}

static int call_value(struct vmctl_context *context, const char *path,
			      const char *method, ipcbus_value *arguments,
			      ipcbus_result *result)
{
	memset(result, 0, sizeof(*result));
	result->timeout_ms = context->timeout_ms;
	if (ipcbus_call_method(context->bus, path, method, arguments, result) < 0)
		return errno;
	if (result->status < 0) {
		int error = -result->status;

		ipcbus_result_release(context->bus, result);
		return error;
	}
	if (result->flags & IPCBUS_MSGF_ERROR) {
		ipcbus_result_release(context->bus, result);
		return EIO;
	}
	return 0;
}

static int read_value(struct vmctl_context *context, const char *path,
			      const char *property, ipcbus_result *result)
{
	memset(result, 0, sizeof(*result));
	result->timeout_ms = context->timeout_ms;
	if (ipcbus_read_property(context->bus, path, property, result) < 0)
		return errno;
	if (result->status < 0) {
		int error = -result->status;

		ipcbus_result_release(context->bus, result);
		return error;
	}
	if (result->flags & IPCBUS_MSGF_ERROR) {
		ipcbus_result_release(context->bus, result);
		return EIO;
	}
	return 0;
}

static int info(struct vmctl_context *context, uint64_t *epoch,
		uint64_t *platform_generation)
{
	ipcbus_result result;
	ipcbus_view value;
	int64_t number;
	int error;

	error = read_value(context, context->service, "Info", &result);
	if (error)
		return error;
	value = result.value;
	if (ipcbus_view_type(value) != IPCBUS_TYPE_MAP ||
	    !ipcbus_view_int(ipcbus_view_get(value, "epoch"), &number) ||
	    number < 1)
		error = EPROTO;
	else {
		*epoch = (uint64_t)number;
		if (platform_generation) {
			if (!ipcbus_view_int(ipcbus_view_get(value,
								"platform_generation"), &number) ||
			    number < 0)
				error = EPROTO;
			else
				*platform_generation = (uint64_t)number;
		}
	}
	ipcbus_result_release(context->bus, &result);
	return error;
}

static int request_name(char *buffer, size_t size)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
		return errno;
	if (snprintf(buffer, size, "vmctl.%llu.%u",
		     (unsigned long long)now.tv_nsec, ++request_serial) >=
	    (int)size)
		return EOVERFLOW;
	return 0;
}

static int parse_instance(const char *text, uint64_t *instance)
{
	if (!parse_u64(text, instance) || !*instance || *instance > INT64_MAX)
		return EINVAL;
	return 0;
}

static int vm_path(struct vmctl_context *context, const char *text,
		   char *path, size_t size, uint64_t *instance)
{
	int result;
	const char *suffix;

	if (!text || !*text)
		return EINVAL;
	if (text[0] == '/') {
		size_t service_len = strlen(context->service);
		size_t text_len = strlen(text);

		if (text_len <= service_len ||
		    strncmp(text, context->service, service_len) ||
		    text[service_len] != '/' ||
		    strlcpy(path, text, size) >= size)
			return EINVAL;
		suffix = strrchr(text, '/');
		if (!suffix)
			return EINVAL;
		result = parse_instance(suffix + 1, instance);
		if (result)
			return result ? result : EINVAL;
		return 0;
	}
	result = parse_instance(text, instance);
	if (result)
		return result;
	if (snprintf(path, size, "%s/vms/%llu", context->service,
		     (unsigned long long)*instance) >= (int)size)
		return ENAMETOOLONG;
	return 0;
}

static void print_result(struct vmctl_context *context, ipcbus_view value)
{
	if (context->json) {
		value_print(stdout, value, -1);
		putchar('\n');
	}
}

static int list_command(struct vmctl_context *context, int argc, char **argv)
{
	ipcbus_value *arguments;
	ipcbus_result result;
	ipcbus_view items;
	int error;
	(void)argv;

	if (argc)
		return invalid("list takes no arguments");
	arguments = ipcbus_value_map();
	if (!arguments)
		return fail("allocate List request", ENOMEM);
	ipcbus_value_set(arguments, "cursor", ipcbus_value_null());
	ipcbus_value_set(arguments, "limit", ipcbus_value_int(64));
	ipcbus_value_set(arguments, "epoch", ipcbus_value_null());
	ipcbus_value_set(arguments, "revision", ipcbus_value_null());
	error = call_value(context, context->service, "List", arguments, &result);
	ipcbus_value_free(arguments);
	if (error)
		return fail("List", error);
	items = ipcbus_view_get(result.value, "items");
	if (ipcbus_view_type(items) != IPCBUS_TYPE_ARRAY) {
		ipcbus_result_release(context->bus, &result);
		return fail("List: malformed reply", EPROTO);
	}
	if (context->json)
		print_result(context, result.value);
	else {
		for (size_t i = 0; i < ipcbus_view_count(items); i++) {
			ipcbus_view item = ipcbus_view_at(items, i);
			int64_t instance;
			const char *path = ipcbus_view_string(
				ipcbus_view_get(item, "path"), NULL);

			if (!path || !ipcbus_view_int(ipcbus_view_get(item,
										"instance"), &instance) ||
			    instance < 1) {
				ipcbus_result_release(context->bus, &result);
				return fail("List: malformed item", EPROTO);
			}
			printf("%lld %s\n", (long long)instance, path);
		}
	}
	ipcbus_result_release(context->bus, &result);
	return 0;
}

static int owner_method(int bus, ipcbus_call *call,
			const ipcbus_message *message, void *data)
{
	(void)bus;
	(void)call;
	(void)message;
	(void)data;
	return -ENOTSUP;
}

struct vmctl_wait_state {
	bool operation;
	bool gone;
	bool failed;
	bool committed;
	char state[24];
};

static uint64_t vmctl_now_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
		return 0;
	return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void vmctl_wait_event(int bus, int subscription,
				 const ipcbus_message *message, void *data)
{
	struct vmctl_wait_state *wait = data;
	ipcbus_view value;
	const char *state;
	int64_t number;

	(void)bus;
	(void)subscription;
	if (message->type == IPCBUS_MSG_HANGUP ||
	    message->type == IPCBUS_MSG_LOST) {
		wait->gone = true;
		return;
	}
	if (message->type != IPCBUS_MSG_UP &&
	    message->type != IPCBUS_MSG_CHANGED)
		return;
	value = message->value;
	state = ipcbus_view_string(ipcbus_view_get(value, "state"), NULL);
	if (state && !strcmp(state, "failed"))
		wait->failed = true;
	if (state) {
		strlcpy(wait->state, state, sizeof(wait->state));
		if (wait->operation && !strcmp(state, "committed"))
			wait->committed = true;
	}
	if (wait->operation && state && !strcmp(state, "failed"))
		wait->failed = true;
	if (wait->operation && ipcbus_view_type(ipcbus_view_get(value,
								"error")) == IPCBUS_TYPE_MAP &&
	    ipcbus_view_int(ipcbus_view_get(ipcbus_view_get(value,
										"error"), "errno"), &number) &&
	    number)
		wait->failed = true;
}

static int vmctl_wait_control(struct vmctl_context *context,
				      const char *vm_path, const char *operation_path,
				      const char *target, uint64_t timeout)
{
	struct vmctl_wait_state vm = { 0 }, operation = { .operation = true };
	uint64_t end = vmctl_now_ms() + timeout;
	int vm_watch, operation_watch;

	vm_watch = ipcbus_watch_property(context->bus, vm_path, "Status",
					vmctl_wait_event, &vm);
	if (vm_watch < 0)
		return errno == ENOENT ? VMCTL_EXIT_GONE : 1;
	operation_watch = ipcbus_watch_property(context->bus, operation_path,
							"Status", vmctl_wait_event,
							&operation);
	if (operation_watch < 0 && errno != ENOENT) {
		ipcbus_close(vm_watch);
		return 1;
	}
	(void)ipcbus_poll(context->bus, 0);
	for (;;) {
		uint64_t now = vmctl_now_ms();
		int wait_ms;

		if (vm.gone)
			break;
		if (vm.failed || operation.failed)
			break;
		if (!strcmp(vm.state, target)) {
			ipcbus_close(vm_watch);
			if (operation_watch >= 0)
				ipcbus_close(operation_watch);
			return 0;
		}
		if (now >= end)
			break;
		wait_ms = (int)(end - now);
		if (wait_ms > 100)
			wait_ms = 100;
		if (ipcbus_poll(context->bus, wait_ms) < 0 && errno != EINTR) {
			ipcbus_close(vm_watch);
			if (operation_watch >= 0)
				ipcbus_close(operation_watch);
			return 1;
		}
	}
	ipcbus_close(vm_watch);
	if (operation_watch >= 0)
		ipcbus_close(operation_watch);
	if (vm.gone)
		return VMCTL_EXIT_GONE;
	if (vm.failed || operation.failed)
		return VMCTL_EXIT_FAILED;
	return VMCTL_EXIT_TIMEOUT;
}

static int make_config(ipcbus_value *config, uint64_t cpus, uint64_t memory,
			       const char *cmdline, const char *serial, bool console)
{
	ipcbus_value *devices = ipcbus_value_array();
	ipcbus_value *device;

	if (!devices)
		return ENOMEM;
	ipcbus_value_set(config, "architecture", ipcbus_value_string("arm64"));
	ipcbus_value_set(config, "cpus", ipcbus_value_int((int64_t)cpus));
	ipcbus_value_set(config, "memory_bytes", ipcbus_value_int((int64_t)memory));
	ipcbus_value_set(config, "memory_model", ipcbus_value_string("host"));
	ipcbus_value_set(config, "format", ipcbus_value_string("raw"));
	ipcbus_value_set(config, "cmdline", ipcbus_value_string(cmdline));
	if (serial) {
		device = ipcbus_value_map();
		if (!device) {
			ipcbus_value_free(devices);
			return ENOMEM;
		}
		ipcbus_value_set(device, "type", ipcbus_value_string(serial));
		ipcbus_value_set(device, "backend", ipcbus_value_string(
									console ? "console" : "null"));
		ipcbus_value_append(devices, device);
	}
	ipcbus_value_set(config, "devices", devices);
	return 0;
}

static int create_command(struct vmctl_context *context, int argc, char **argv)
{
	const char *name, *kernel_path, *cmdline = "";
	const char *serial = NULL;
	uint64_t cpus = 1, memory = 0, platform_generation, image_size, epoch;
	bool console = false, hold = false;
	uint64_t hold_ms = 0;
	int image = -1, marker = -1, error;
	struct stat status;
	char request[65], marker_path[96];
	ipcbus_value *arguments = NULL, *config = NULL, *resources = NULL;
	ipcbus_value *images = NULL, *lifetime = NULL;
	ipcbus_result result;
	int option;

	if (argc < 2)
		return invalid("usage: vmctl create NAME KERNEL [OPTIONS]");
	name = argv[0];
	kernel_path = argv[1];
	for (option = 2; option < argc; option++) {
		if (!strcmp(argv[option], "--memory")) {
			if (option + 1 >= argc)
				return invalid_option("--memory", "requires a value");
			if (!parse_size(argv[++option], &memory))
				return invalid_option("--memory", "has an invalid value");
		} else if (!strcmp(argv[option], "--cpus")) {
			if (option + 1 >= argc)
				return invalid_option("--cpus", "requires a value");
			if (!parse_u64(argv[++option], &cpus) || !cpus || cpus > INT64_MAX)
				return invalid_option("--cpus", "has an invalid value");
		} else if (!strcmp(argv[option], "--cmdline")) {
			if (option + 1 >= argc)
				return invalid_option("--cmdline", "requires a value");
			cmdline = argv[++option];
		} else if (!strcmp(argv[option], "--serial")) {
			if (option + 1 >= argc)
				return invalid_option("--serial", "requires a value");
			serial = argv[++option];
			if (strcmp(serial, "pl011") && strcmp(serial, "ns16550"))
				return invalid_option("--serial", "must be pl011 or ns16550");
		} else if (!strcmp(argv[option], "--console")) {
			console = true;
			if (!serial)
				serial = "pl011";
		} else if (!strcmp(argv[option], "--hold")) {
			hold = true;
		} else if (!strcmp(argv[option], "--hold-ms")) {
			if (option + 1 >= argc)
				return invalid_option("--hold-ms", "requires a value");
			if (!parse_u64(argv[++option], &hold_ms) || hold_ms > 60000)
				return invalid_option("--hold-ms", "has an invalid value");
			hold = true;
		} else {
			char message[96];

			snprintf(message, sizeof(message), "unknown create option %s",
				 argv[option]);
			return invalid(message);
		}
	}
	if (strlen(name) == 0 || strlen(name) > 63 || strchr(name, '/') ||
	    strlen(cmdline) > 4095)
		return invalid("invalid name or command line");
	image = open(kernel_path, O_RDONLY | O_CLOEXEC);
	if (image < 0)
		return fail("open kernel image", errno);
	if (fstat(image, &status) < 0 || !S_ISREG(status.st_mode) ||
	    status.st_size <= 0) {
		error = EINVAL;
		goto out;
	}
	image_size = (uint64_t)status.st_size;
	if (!memory)
		memory = image_size < VMCTL_MIN_MEMORY ? VMCTL_MIN_MEMORY : image_size;
	if (memory < image_size || memory > VMCTL_MAX_MEMORY) {
		error = ERANGE;
		goto out;
	}
	memory = (memory + VMCTL_MIB - 1) / VMCTL_MIB * VMCTL_MIB;
	error = info(context, &epoch, &platform_generation);
	(void)epoch;
	if (error)
		goto out;
	error = request_name(request, sizeof(request));
	if (error)
		goto out;
	if (snprintf(marker_path, sizeof(marker_path), "/vmctl/%llu",
		     (unsigned long long)ipcbus_bus_id(context->bus)) >=
	    (int)sizeof(marker_path)) {
		error = ENAMETOOLONG;
		goto out;
	}
	marker = ipcbus_create_method(context->bus, marker_path, "Owner",
					owner_method, NULL);
	if (marker < 0) {
		error = errno;
		goto out;
	}
	config = ipcbus_value_map();
	resources = ipcbus_value_map();
	images = ipcbus_value_map();
	lifetime = ipcbus_value_map();
	arguments = ipcbus_value_map();
	if (!config || !resources || !images || !lifetime || !arguments) {
		error = ENOMEM;
		goto out;
	}
	error = make_config(config, cpus, memory, cmdline, serial, console);
	if (error)
		goto out;
	ipcbus_value_set(resources, "memory_max_bytes",
				ipcbus_value_int((int64_t)(memory * 2 + 64 * VMCTL_MIB)));
	ipcbus_value_set(resources, "cpu_quota_us", ipcbus_value_int(100000));
	ipcbus_value_set(resources, "pids_max", ipcbus_value_int(32));
	ipcbus_value_set(images, "kernel", ipcbus_value_fd(image));
	ipcbus_value_set(lifetime, "path", ipcbus_value_string(marker_path));
	ipcbus_value_set(lifetime, "member", ipcbus_value_string("Owner"));
	ipcbus_value_set(arguments, "version", ipcbus_value_int(1));
	ipcbus_value_set(arguments, "request", ipcbus_value_string(request));
	ipcbus_value_set(arguments, "platform_generation",
				ipcbus_value_int((int64_t)platform_generation));
	ipcbus_value_set(arguments, "name", ipcbus_value_string(name));
	ipcbus_value_set(arguments, "config", config);
	config = NULL;
	ipcbus_value_set(arguments, "resources", resources);
	resources = NULL;
	ipcbus_value_set(arguments, "images", images);
	images = NULL;
	ipcbus_value_set(arguments, "lifetime", lifetime);
	lifetime = NULL;
	error = call_value(context, context->service, "Create", arguments, &result);
	if (error)
		goto out;
	if (context->json)
		print_result(context, result.value);
	else {
		const char *path = ipcbus_view_string(ipcbus_view_get(result.value,
										"vm"), NULL);
		int64_t instance;

		if (!path || !ipcbus_view_int(ipcbus_view_get(result.value,
										"instance"), &instance)) {
			error = EPROTO;
			goto release_result;
		}
		printf("%lld %s\n", (long long)instance, path);
	}
release_result:
	ipcbus_result_release(context->bus, &result);
	if (error)
		goto out;
	if (hold) {
		struct sigaction old_int, old_term, action = {
			.sa_handler = hold_signal,
		};

		sigemptyset(&action.sa_mask);
		sigaction(SIGINT, &action, &old_int);
		sigaction(SIGTERM, &action, &old_term);
		fprintf(stderr, "vmctl: lease held; press Ctrl-C to release\n");
		if (hold_ms) {
			while (!hold_done) {
				int wait_result = poll(NULL, 0, (int)hold_ms);

				if (!wait_result || (wait_result < 0 && errno != EINTR))
					break;
			}
		} else {
			while (!hold_done)
				pause();
		}
		sigaction(SIGINT, &old_int, NULL);
		sigaction(SIGTERM, &old_term, NULL);
		hold_done = 0;
	}
out:
	ipcbus_value_free(arguments);
	ipcbus_value_free(config);
	ipcbus_value_free(resources);
	ipcbus_value_free(images);
	ipcbus_value_free(lifetime);
	if (marker >= 0)
		ipcbus_close(marker);
	if (image >= 0)
		close(image);
	return error ? fail("Create", error) : 0;
}

static int control_command(struct vmctl_context *context, const char *method,
				   int argc, char **argv)
{
	char path[256], request[65];
	uint64_t instance, epoch;
	int64_t revision;
	uint64_t timeout = context->timeout_ms;
	ipcbus_result status, result;
	ipcbus_value *arguments;
	int error;

	if (argc < 1)
		return invalid("missing VM instance");
	error = vm_path(context, argv[0], path, sizeof(path), &instance);
	if (error)
		return fail("invalid VM instance", error);
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--timeout")) {
			if (i + 1 >= argc)
				return invalid_option("--timeout", "requires a value");
			if (!parse_u64(argv[++i], &timeout) || timeout < 1 ||
			    timeout > 60000)
				return invalid_option("--timeout", "has an invalid value");
			continue;
		}
		return invalid_option(argv[i], "is not valid for this command");
	}
	error = info(context, &epoch, NULL);
	if (error)
		return fail("read vmmgrd Info", error);
	error = read_value(context, path, "Status", &status);
	if (error) {
		if (error == ENOENT || error == ESTALE || error == ESRCH)
			return VMCTL_EXIT_GONE;
		return fail("read VM Status", error);
	}
	if (!ipcbus_view_int(ipcbus_view_get(status.value, "revision"),
				     &revision) || revision < 1) {
		ipcbus_result_release(context->bus, &status);
		return fail("VM Status: malformed reply", EPROTO);
	}
	ipcbus_result_release(context->bus, &status);
	error = request_name(request, sizeof(request));
	if (error)
		return fail("make request id", error);
	arguments = ipcbus_value_map();
	if (!arguments)
		return fail("allocate control request", ENOMEM);
	ipcbus_value_set(arguments, "epoch", ipcbus_value_int((int64_t)epoch));
	ipcbus_value_set(arguments, "instance", ipcbus_value_int((int64_t)instance));
	ipcbus_value_set(arguments, "request", ipcbus_value_string(request));
	if (!strcmp(method, "Start"))
		ipcbus_value_set(arguments, "expected_revision",
				ipcbus_value_int(revision));
	else if (!strcmp(method, "Stop"))
		ipcbus_value_set(arguments, "timeout_ms",
				ipcbus_value_int((int64_t)(timeout > 10000 ? 10000 :
									 timeout)));
	error = call_value(context, path, method, arguments, &result);
	ipcbus_value_free(arguments);
	if (error == ENOENT || error == ESTALE || error == ESRCH)
		return VMCTL_EXIT_GONE;
	if (error)
		return fail(method, error);
	if (context->json)
		print_result(context, result.value);
	else {
		const char *operation = ipcbus_view_string(ipcbus_view_get(
									result.value, "operation"), NULL);
		if (operation)
			printf("%s\n", operation);
	}
	if (!error) {
		const char *operation = ipcbus_view_string(ipcbus_view_get(
									result.value, "operation"), NULL);
		int wait_error;

		if (!operation)
			wait_error = EPROTO;
		else
			wait_error = vmctl_wait_control(context, path, operation,
							!strcmp(method, "Start") ?
							"running" : "stopped", timeout);
		if (wait_error) {
			ipcbus_result_release(context->bus, &result);
			return wait_error;
		}
	}
	ipcbus_result_release(context->bus, &result);
	return 0;
}

static int relay(int stream)
{
	char *buffer = malloc(4096);
	bool input_open = true, stream_open = true;
	int error = 0;

	if (!buffer)
		return ENOMEM;

	while (stream_open) {
		struct pollfd fds[2];
		int count = 0;

		if (input_open)
			fds[count++] = (struct pollfd){ STDIN_FILENO, POLLIN, 0 };
		int stream_index = count;
		fds[count++] = (struct pollfd){ stream, POLLIN, 0 };
		if (poll(fds, count, -1) < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}
		if (input_open && (fds[0].revents & (POLLIN | POLLHUP))) {
			ssize_t length = read(STDIN_FILENO, buffer, sizeof(buffer));

			if (length <= 0)
				input_open = false;
			else if (write(stream, buffer, (size_t)length) < 0 &&
				 errno != EPIPE) {
				error = errno;
				break;
			}
		}
		if (fds[stream_index].revents & (POLLIN | POLLHUP)) {
			ssize_t length = read(stream, buffer, sizeof(buffer));

			if (length <= 0)
				stream_open = false;
			else if (write(STDOUT_FILENO, buffer, (size_t)length) < 0) {
				error = errno;
				break;
			}
		}
	}
	free(buffer);
	return error;
}

static int console_command(struct vmctl_context *context, int argc, char **argv)
{
	char path[256], request[65];
	uint64_t instance, epoch;
	ipcbus_value *arguments;
	ipcbus_result *result;
	int stream, error;

	if (context->json)
		return invalid("--json cannot be used with console");
	if (argc != 1)
		return invalid("usage: vmctl console INSTANCE");
	error = vm_path(context, argv[0], path, sizeof(path), &instance);
	if (error)
		return fail("invalid VM instance", error);
	error = info(context, &epoch, NULL);
	if (error)
		return fail("read vmmgrd Info", error);
	error = request_name(request, sizeof(request));
	if (error)
		return fail("make request id", error);
	arguments = ipcbus_value_map();
	if (!arguments)
		return fail("allocate console request", ENOMEM);
	result = calloc(1, sizeof(*result));
	if (!result) {
		ipcbus_value_free(arguments);
		return fail("allocate console reply", ENOMEM);
	}
	ipcbus_value_set(arguments, "epoch", ipcbus_value_int((int64_t)epoch));
	ipcbus_value_set(arguments, "instance", ipcbus_value_int((int64_t)instance));
	ipcbus_value_set(arguments, "request", ipcbus_value_string(request));
	error = call_value(context, path, "Console", arguments, result);
	ipcbus_value_free(arguments);
	if (error) {
		free(result);
		return fail("Console", error);
	}
	stream = ipcbus_view_take_fd(ipcbus_view_get(result->value, "stream"));
	ipcbus_result_release(context->bus, result);
	free(result);
	if (stream < 0)
		return fail("Console: malformed reply", EPROTO);
	error = relay(stream);
	close(stream);
	return error ? fail("console relay", error) : 0;
}

int vmctl_dispatch(struct vmctl_context *context, int argc, char **argv)
{
	if (!argc)
		return invalid("missing command");
	if (!strcmp(argv[0], "list"))
		return list_command(context, argc - 1, argv + 1);
	if (!strcmp(argv[0], "create"))
		return create_command(context, argc - 1, argv + 1);
	if (!strcmp(argv[0], "start"))
		return control_command(context, "Start", argc - 1, argv + 1);
	if (!strcmp(argv[0], "stop"))
		return control_command(context, "Stop", argc - 1, argv + 1);
	if (!strcmp(argv[0], "console"))
		return console_command(context, argc - 1, argv + 1);
	return invalid("unknown command (use list, create, start, stop, or console)");
}
