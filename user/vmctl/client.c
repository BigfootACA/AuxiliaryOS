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

static uint64_t vmctl_now_ms(void);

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

static int vmctl_report_result(const char *stage, int result)
{
	switch (result) {
	case VMCTL_EXIT_TIMEOUT:
		fprintf(stderr, "vmctl: %s: timed out\n", stage);
		return VMCTL_EXIT_TIMEOUT;
	case VMCTL_EXIT_GONE:
		fprintf(stderr, "vmctl: %s: VM is gone\n", stage);
		return VMCTL_EXIT_GONE;
	case VMCTL_EXIT_FAILED:
		fprintf(stderr, "vmctl: %s: operation failed\n", stage);
		return VMCTL_EXIT_FAILED;
	default:
		fprintf(stderr, "vmctl: %s: internal or service failure\n", stage);
		return VMCTL_EXIT_INTERNAL;
	}
}

static int vmctl_error_result(const char *stage, int error)
{
	if (error == ETIMEDOUT)
		return vmctl_report_result(stage, VMCTL_EXIT_TIMEOUT);
	if (error == ENOENT || error == ESTALE || error == ESRCH ||
	    error == ESHUTDOWN)
		return vmctl_report_result(stage, VMCTL_EXIT_GONE);
	fprintf(stderr, "vmctl: %s: %s\n", stage, strerror(error));
	return VMCTL_EXIT_INTERNAL;
}

static int vmctl_operation_error(const char *stage, int error)
{
	if (error == ETIMEDOUT)
		return vmctl_report_result(stage, VMCTL_EXIT_TIMEOUT);
	if (error == ENOENT || error == ESTALE || error == ESRCH ||
	    error == ESHUTDOWN)
		return vmctl_report_result(stage, VMCTL_EXIT_GONE);
	if (error == EBUSY || error == EALREADY || error == ECANCELED ||
	    error == EACCES || error == EPERM || error == EINVAL ||
	    error == ERANGE || error == ENOSPC || error == ENOTSUP ||
	    error == EIO || error == EAGAIN)
		return vmctl_report_result(stage, VMCTL_EXIT_FAILED);
	fprintf(stderr, "vmctl: %s: %s\n", stage, strerror(error));
	return VMCTL_EXIT_INTERNAL;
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

static int vmctl_limited_context(const struct vmctl_context *context,
					uint64_t deadline,
					struct vmctl_context *limited)
{
	uint64_t now = vmctl_now_ms();
	uint64_t remaining;

	if (now >= deadline)
		return ETIMEDOUT;
	remaining = deadline - now;
	if (remaining > INT_MAX)
		remaining = INT_MAX;
	if (!remaining)
		remaining = 1;
	*limited = *context;
	limited->timeout_ms = (int)remaining;
	return 0;
}

static int call_value_until(struct vmctl_context *context, uint64_t deadline,
				    const char *path, const char *method,
				    ipcbus_value *arguments, ipcbus_result *result)
{
	struct vmctl_context limited;
	int error = vmctl_limited_context(context, deadline, &limited);

	if (error)
		return error;
	return call_value(&limited, path, method, arguments, result);
}

static int read_value_until(struct vmctl_context *context, uint64_t deadline,
				    const char *path, const char *property,
				    ipcbus_result *result)
{
	struct vmctl_context limited;
	int error = vmctl_limited_context(context, deadline, &limited);

	if (error)
		return error;
	return read_value(&limited, path, property, result);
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

static int info_until(struct vmctl_context *context, uint64_t deadline,
			      uint64_t *epoch, uint64_t *platform_generation)
{
	ipcbus_result result;
	ipcbus_view value;
	int64_t number;
	int error;

	error = read_value_until(context, deadline, context->service, "Info",
					&result);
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
		return vmctl_error_result("List", error);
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
	bool resync;
	bool hangup;
	bool malformed;
	bool identity_bad;
	uint64_t epoch;
	uint64_t instance;
	uint64_t min_revision;
	char state[24];
};

static uint64_t vmctl_now_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
		return 0;
	return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int vmctl_status_identity(ipcbus_view value,
					 const struct vmctl_wait_state *wait)
{
	int64_t epoch, instance, revision;

	if (ipcbus_view_type(value) != IPCBUS_TYPE_MAP ||
	    !ipcbus_view_int(ipcbus_view_get(value, "epoch"), &epoch) ||
	    !ipcbus_view_int(ipcbus_view_get(value, "instance"), &instance) ||
	    !ipcbus_view_int(ipcbus_view_get(value, "revision"), &revision) ||
	    epoch < 1 || instance < 1 || revision < 1)
		return EPROTO;
	if ((uint64_t)epoch != wait->epoch ||
	    (uint64_t)instance != wait->instance ||
	    (uint64_t)revision < wait->min_revision)
		return ESTALE;
	return 0;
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
	if (message->type == IPCBUS_MSG_HANGUP) {
		if (wait->operation)
			wait->resync = wait->hangup = true;
		else
			wait->gone = true;
		return;
	}
	if (message->type == IPCBUS_MSG_LOST ||
	    message->type == IPCBUS_MSG_UP) {
		wait->resync = true;
		return;
	}
	if (message->type != IPCBUS_MSG_CHANGED)
		return;
	value = message->value;
	{
		int identity_error = vmctl_status_identity(value, wait);

		if (identity_error == ESTALE) {
			wait->identity_bad = true;
			return;
		}
		if (identity_error) {
			wait->malformed = true;
			return;
		}
	}
	if (ipcbus_view_type(value) != IPCBUS_TYPE_MAP) {
		wait->malformed = true;
		return;
	}
	state = ipcbus_view_string(ipcbus_view_get(value, "state"), NULL);
	if (!state) {
		wait->malformed = true;
		return;
	}
	if (state && (!strcmp(state, "failed") ||
		      (!wait->operation && !strcmp(state, "quarantined"))))
		wait->failed = true;
	if (state && !wait->operation && !strcmp(state, "destroyed"))
		wait->gone = true;
	if (state) {
		strlcpy(wait->state, state, sizeof(wait->state));
		if (wait->operation && !strcmp(state, "committed"))
			wait->committed = true;
	}
	if (wait->operation && state && (!strcmp(state, "failed") ||
							!strcmp(state, "cancelled")))
		wait->failed = true;
	if (wait->operation && ipcbus_view_type(ipcbus_view_get(value,
								"error")) == IPCBUS_TYPE_MAP &&
	    ipcbus_view_int(ipcbus_view_get(ipcbus_view_get(value,
										"error"), "errno"), &number) &&
	    number)
		wait->failed = true;
}

static int vmctl_wait_status(struct vmctl_context *context, uint64_t deadline,
				     const char *path,
				     struct vmctl_wait_state *wait)
{
	ipcbus_result result;
	const char *state;
	int error;

	error = read_value_until(context, deadline, path, "Status", &result);
	if (error)
		return error;
	error = vmctl_status_identity(result.value, wait);
	if (error)
		goto out;
	state = ipcbus_view_string(ipcbus_view_get(result.value, "state"),
					   NULL);
	if (!state) {
		error = EPROTO;
		goto out;
	}
	if (!wait->operation && !strcmp(state, "destroyed"))
		wait->gone = true;
	else if (!wait->operation && (!strcmp(state, "failed") ||
						      !strcmp(state, "quarantined")))
		wait->failed = true;
	else if (wait->operation && (!strcmp(state, "failed") ||
							!strcmp(state, "cancelled")))
		wait->failed = true;
	strlcpy(wait->state, state, sizeof(wait->state));
	if (wait->operation && !strcmp(state, "committed"))
		wait->committed = true;
	if (wait->operation && ipcbus_view_type(ipcbus_view_get(result.value,
									"error")) == IPCBUS_TYPE_MAP)
		wait->failed = true;
	error = 0;
out:
	ipcbus_result_release(context->bus, &result);
	return error;
}

static int vmctl_wait_control(struct vmctl_context *context,
				      const char *vm_path, const char *operation_path,
				      const char *target, uint64_t deadline,
				      uint64_t epoch, uint64_t instance,
				      uint64_t revision, uint64_t operation_instance)
{
	struct vmctl_wait_state vm = { 0 }, operation = { .operation = true };
	int vm_watch, operation_watch;
	int error = 0;
	bool reached = false;

	vm.epoch = operation.epoch = epoch;
	vm.instance = instance;
	vm.min_revision = revision;
	operation.instance = operation_instance;
	operation.min_revision = 1;

	vm_watch = ipcbus_watch_property(context->bus, vm_path, "Status",
					vmctl_wait_event, &vm);
	if (vm_watch < 0)
		return errno == ENOENT || errno == ESHUTDOWN ?
			VMCTL_EXIT_GONE : VMCTL_EXIT_INTERNAL;
	operation_watch = ipcbus_watch_property(context->bus, operation_path,
							"Status", vmctl_wait_event,
							&operation);
	if (operation_watch < 0) {
		ipcbus_close(vm_watch);
		return errno == ENOENT || errno == ESHUTDOWN ?
			VMCTL_EXIT_GONE : VMCTL_EXIT_INTERNAL;
	}
	if (ipcbus_poll(context->bus, 0) < 0 && errno != EINTR) {
		error = VMCTL_EXIT_INTERNAL;
		goto finish;
	}
	error = vmctl_wait_status(context, deadline, vm_path, &vm);
	if (error)
		goto finish;
	error = vmctl_wait_status(context, deadline, operation_path, &operation);
	if (error && error != ENOENT && error != ESTALE && error != ESRCH &&
	    error != ESHUTDOWN)
		goto finish;
	if (error == ENOENT || error == ESTALE || error == ESRCH ||
	    error == ESHUTDOWN)
		error = 0;
	if (!strcmp(vm.state,target))
		reached=true;
	for (;;) {
		uint64_t now;
		int wait_ms;

		now = vmctl_now_ms();
		if (vm.gone)
			break;
		if (vm.identity_bad || operation.identity_bad) {
			error = ESTALE;
			break;
		}
		if (vm.failed || operation.failed)
			break;
		if (vm.malformed || operation.malformed) {
			error = VMCTL_EXIT_INTERNAL;
			break;
		}
		if (vm.resync || operation.resync) {
			vm.resync = false;
			operation.resync = false;
			error = vmctl_wait_status(context, deadline, vm_path, &vm);
			if (error)
				break;
			if (!strcmp(vm.state, target)) {
				reached = true;
				error = 0;
				break;
			}
			error = vmctl_wait_status(context, deadline, operation_path,
							  &operation);
			if (error == ENOENT || error == ESTALE || error == ESRCH ||
			    error == ESHUTDOWN) {
				if (operation.hangup && !strcmp(vm.state, target))
					operation.committed = true;
				else
					operation.failed = true;
				error = 0;
			} else if (error)
				break;
		}
		if (reached || !strcmp(vm.state, target)) {
			reached = true;
			break;
		}
		if (now >= deadline)
			break;
		wait_ms = (int)(deadline - now);
		if (wait_ms > 100)
			wait_ms = 100;
		if (ipcbus_poll(context->bus, wait_ms) < 0 && errno != EINTR) {
			error = VMCTL_EXIT_INTERNAL;
			break;
		}
	}
	finish:
	if (error == ETIMEDOUT)
		error = VMCTL_EXIT_TIMEOUT;
	else if (error)
		error = error == ENOENT || error == ESTALE || error == ESRCH ||
			error == ESHUTDOWN ?
			VMCTL_EXIT_GONE : VMCTL_EXIT_INTERNAL;
	else if (vm.gone)
		error = VMCTL_EXIT_GONE;
	else if (vm.failed || operation.failed)
		error = VMCTL_EXIT_FAILED;
	else if (reached)
		error = 0;
	else if (vmctl_now_ms() >= deadline)
		error = VMCTL_EXIT_TIMEOUT;
	else
		error = VMCTL_EXIT_INTERNAL;
out:
	ipcbus_close(vm_watch);
	ipcbus_close(operation_watch);
	return error;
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
		return invalid("usage: vmctl create NAME KERNEL [CREATE_OPTIONS]");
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
			if (!parse_u64(argv[++option], &hold_ms) || !hold_ms ||
			    hold_ms > 60000)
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
	if (marker < 0 || ipcbus_chmod(marker, 0700) < 0) {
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
		sigset_t blocked,old_mask;
		struct sigaction old_int, old_term, action = {
			.sa_handler = hold_signal,
		};

		sigemptyset(&action.sa_mask);
		sigemptyset(&blocked);
		sigaddset(&blocked,SIGINT);
		sigaddset(&blocked,SIGTERM);
		sigprocmask(SIG_BLOCK,&blocked,&old_mask);
		sigaction(SIGINT, &action, &old_int);
		sigaction(SIGTERM, &action, &old_term);
		fprintf(stderr, "vmctl: lease held; press Ctrl-C to release\n");
		if (hold_ms) {
			while (!hold_done) {
					struct timespec timeout={
						.tv_sec=(time_t)(hold_ms/1000),
						.tv_nsec=(long)(hold_ms%1000)*1000000L,
					};
					int wait_result=ppoll(NULL,0,&timeout,&old_mask);
					if(wait_result<0&&errno!=EINTR)
					break;
					if(!wait_result)break;
			}
		} else {
			while (!hold_done)
					sigsuspend(&old_mask);
		}
		sigaction(SIGINT, &old_int, NULL);
		sigaction(SIGTERM, &old_term, NULL);
		sigprocmask(SIG_SETMASK,&old_mask,NULL);
		hold_done = 0;
	} else
		fprintf(stderr,"vmctl: VM lease ends when this command exits; use --hold to keep it running\n");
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
	return error ? vmctl_error_result("Create", error) : 0;
}

static int control_command(struct vmctl_context *context, const char *method,
				   int argc, char **argv)
{
	char path[256], request[65];
	uint64_t instance, epoch;
	int64_t revision, status_epoch, status_instance;
	uint64_t timeout = context->timeout_ms;
	uint64_t command_start = vmctl_now_ms(), deadline;
	int64_t operation_instance;
	ipcbus_result status, result;
	ipcbus_value *arguments;
	int error;

	if (argc < 1)
		return invalid("missing VM instance");
	error = vm_path(context, argv[0], path, sizeof(path), &instance);
	if (error)
		return invalid("invalid VM instance");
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
	deadline = command_start + timeout;
	error = info_until(context, deadline, &epoch, NULL);
	if (error)
		return vmctl_error_result("read vmmgrd Info", error);
	error = read_value_until(context, deadline, path, "Status", &status);
	if (error) {
		if (error == ENOENT || error == ESTALE || error == ESRCH ||
		    error == ESHUTDOWN)
			return vmctl_report_result("read VM Status", VMCTL_EXIT_GONE);
		return vmctl_error_result("read VM Status", error);
	}
	if (!ipcbus_view_int(ipcbus_view_get(status.value, "revision"),
				     &revision) || revision < 1 ||
	    !ipcbus_view_int(ipcbus_view_get(status.value, "epoch"),
				     &status_epoch) || status_epoch < 1 ||
	    !ipcbus_view_int(ipcbus_view_get(status.value, "instance"),
				     &status_instance) || status_instance < 1) {
		ipcbus_result_release(context->bus, &status);
		return vmctl_report_result("VM Status: malformed reply",
						VMCTL_EXIT_INTERNAL);
	}
	if ((uint64_t)status_epoch != epoch ||
	    (uint64_t)status_instance != instance) {
		ipcbus_result_release(context->bus, &status);
		return vmctl_report_result("VM Status identity", VMCTL_EXIT_GONE);
	}
	ipcbus_result_release(context->bus, &status);
	error = request_name(request, sizeof(request));
	if (error)
		return vmctl_error_result("make request id", error);
	arguments = ipcbus_value_map();
	if (!arguments)
		return vmctl_error_result("allocate control request", ENOMEM);
	ipcbus_value_set(arguments, "epoch", ipcbus_value_int((int64_t)epoch));
	ipcbus_value_set(arguments, "instance", ipcbus_value_int((int64_t)instance));
	ipcbus_value_set(arguments, "request", ipcbus_value_string(request));
	if (!strcmp(method, "Start"))
		ipcbus_value_set(arguments, "expected_revision",
				ipcbus_value_int(revision));
	else if (!strcmp(method, "Stop")) {
		uint64_t remaining = vmctl_now_ms() >= deadline ? 0 :
			deadline - vmctl_now_ms();

		if (!remaining) {
			ipcbus_value_free(arguments);
			return vmctl_report_result(method, VMCTL_EXIT_TIMEOUT);
		}
		ipcbus_value_set(arguments, "timeout_ms",
				ipcbus_value_int((int64_t)(remaining > 10000 ?
									  10000 : remaining)));
	}
	error = call_value_until(context, deadline, path, method, arguments,
					&result);
	ipcbus_value_free(arguments);
	if (error)
		return vmctl_operation_error(method, error);
	if (!error) {
		const char *operation = ipcbus_view_string(ipcbus_view_get(
									result.value, "operation"), NULL);
		int wait_error;
		if (!operation ||
		    !ipcbus_view_int(ipcbus_view_get(result.value, "instance"),
					     &operation_instance) || operation_instance < 1)
			wait_error = VMCTL_EXIT_INTERNAL;
		else
			wait_error = vmctl_wait_control(context, path, operation,
							!strcmp(method, "Start") ?
								"running" : "stopped", deadline,
							epoch, instance, (uint64_t)revision,
							(uint64_t)operation_instance);

		if (wait_error) {
			ipcbus_result_release(context->bus, &result);
			return vmctl_report_result(method, wait_error);
		}
		if (context->json)
			print_result(context, result.value);
		else if (operation)
			printf("%s\n", operation);
	}
	ipcbus_result_release(context->bus, &result);
	return 0;
}

#define VMCTL_RELAY_BUFFER_SIZE 4096U

static int relay_write(int fd,const char*buffer,size_t length){
	while(length){
		ssize_t written=write(fd,buffer,length);
		if(written<0){
			if(errno==EINTR)continue;
			return errno;
		}
		if(!written)return EIO;
		buffer+=written;
		length-=(size_t)written;
	}
	return 0;
}

static int relay(int stream){
	char*buffer=malloc(VMCTL_RELAY_BUFFER_SIZE);
	bool input_open=true,stream_open=true;
	int error=0;
	if(!buffer)return ENOMEM;
	while(stream_open){
		struct pollfd fds[2];
		int count=0,stream_index;
		if(input_open)fds[count++]=(struct pollfd){STDIN_FILENO,
			POLLIN|POLLHUP|POLLERR|POLLNVAL,0};
		stream_index=count;
		fds[count++]=(struct pollfd){stream,POLLIN|POLLHUP|POLLERR|POLLNVAL,0};
		if(poll(fds,count,-1)<0){
			if(errno==EINTR)continue;
			error=errno;break;
		}
		if(input_open){
			short events=fds[0].revents;
			if(events&POLLNVAL){error=EBADF;break;}
			if(events&(POLLIN|POLLHUP|POLLERR)){
				ssize_t length=read(STDIN_FILENO,buffer,VMCTL_RELAY_BUFFER_SIZE);
				if(length<0){
					if(errno==EINTR)continue;
					if(errno!=EPIPE){error=errno;break;}
					input_open=false;
				}else if(!length)input_open=false;
				else if((error=relay_write(stream,buffer,(size_t)length))){
					if(error==EPIPE){input_open=false;error=0;}
					else break;
				}
			}
		}
		{
			short events=fds[stream_index].revents;
			if(events&POLLNVAL){error=EBADF;break;}
			if(events&(POLLIN|POLLHUP|POLLERR)){
				ssize_t length=read(stream,buffer,VMCTL_RELAY_BUFFER_SIZE);
				if(length<0){
					if(errno==EINTR)continue;
					error=errno;break;
				}
				if(!length)stream_open=false;
				else if((error=relay_write(STDOUT_FILENO,buffer,(size_t)length)))break;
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
		return invalid("usage: vmctl console INSTANCE|PATH");
	error = vm_path(context, argv[0], path, sizeof(path), &instance);
	if (error)
		return invalid("invalid VM instance");
	error = info(context, &epoch, NULL);
	if (error)
		return vmctl_error_result("read vmmgrd Info", error);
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
		return vmctl_error_result("Console", error);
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
