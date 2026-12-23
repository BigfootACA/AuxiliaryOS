/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.boot-linux. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <boot-linux.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>

#define BOOTMGR_BUS_PATH "/system/bootmgr"

struct bootlnx_context {
	int bus;
	uint64_t watch;
	const struct aux_app_native_host *host;
	bool pending;
	bool done;
	int error;
	char message[LINUX_BOOT_ERROR_MAX + 64U];
};

static void bootlnx_fini(void *opaque)
{
	struct bootlnx_context *context = opaque;

	if (!context)
		return;
	if (context->host && context->watch && context->host->unwatch_fd)
		(void)context->host->unwatch_fd(context->host->ctx, context->watch);
	if (context->bus >= 0)
		ipcbus_destroy(context->bus);
	free(context);
}

static void bootlnx_done(int bus, int async, const ipcbus_message *message,
	void *opaque)
{
	struct bootlnx_context *context = opaque;

	(void)bus;
	(void)async;
	if (!context || !message)
		return;
	context->pending = false;
	context->done = true;
	context->error = message->error ? message->error :
		(message->status < 0 ? -message->status : 0);
	context->message[0] = 0;
	if (context->error) {
		const char *text = NULL;

		if (!ipcbus_error_name(message->value, message->flags, &text) || !text)
			text = strerror(context->error);
		strlcpy(context->message, text, sizeof(context->message));
	}
}

static int bootlnx_poll(struct script *s, script_value *args, size_t count,
	script_value *result)
{
	struct bootlnx_context *context = script_app_data(s);
	ipcbus_value *reply;
	bool done;

	(void)args;
	if (!context || count) {
		errno = EINVAL;
		return -1;
	}
	if (ipcbus_poll(context->bus, 0) < 0)
		return -1;
	done = context->done;
	context->done = false;
	reply = ipcbus_value_map();
	if (!reply || ipcbus_value_set(reply, "done", ipcbus_value_bool(done)) < 0 ||
	    ipcbus_value_set(reply, "error",
			ipcbus_value_string(context->error ? context->message : "")) < 0) {
		ipcbus_value_free(reply);
		errno = ENOMEM;
		return -1;
	}
	result->value = reply;
	return 0;
}

static int bootlnx_boot(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *kernel, *initrd, *dtb, *cmdline;
	bool use_initrd, use_dtb;
	struct bootlnx_context *context = script_app_data(s);
	int rc;
	ipcbus_writer w;

	(void)s;
	if (count != 6 ||
	    !ipcbus_value_as_bool(args[4].value, &use_initrd) ||
	    !ipcbus_value_as_bool(args[5].value, &use_dtb)) {
		errno = EINVAL;
		return -1;
	}
	(void)result;
	if (!context || context->pending) {
		errno = EBUSY;
		return -1;
	}
	kernel = ipcbus_value_as_string(args[0].value, NULL);
	initrd = ipcbus_value_as_string(args[1].value, NULL);
	dtb = ipcbus_value_as_string(args[2].value, NULL);
	cmdline = ipcbus_value_as_string(args[3].value, NULL);
	if (!kernel || !initrd || !dtb || !cmdline || !kernel[0]) {
		errno = EINVAL;
		return -1;
	}
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "kernel");
	ipcbus_write_string(&w, kernel);
	ipcbus_write_key(&w, "initrd");
	ipcbus_write_string(&w, initrd);
	ipcbus_write_key(&w, "dtb");
	ipcbus_write_string(&w, dtb);
	ipcbus_write_key(&w, "commandline");
	ipcbus_write_string(&w, cmdline);
	ipcbus_write_key(&w, "use_initrd");
	ipcbus_write_bool(&w, use_initrd);
	ipcbus_write_key(&w, "use_dtb");
	ipcbus_write_bool(&w, use_dtb);
	ipcbus_write_map_end(&w);
	if (w.error) {
		rc = -w.error;
		errno = w.error;
	} else {
		ipcbus_set_timeout(context->bus, -1);
		rc = ipcbus_call_method_async_writer(context->bus, BOOTMGR_BUS_PATH,
			"BootLinux", &w, 0, bootlnx_done, context);
		ipcbus_set_timeout(context->bus, 0);
	}
	ipcbus_writer_fini(&w);
	if (rc < 0)
		return -1;
	context->pending = true;
	context->done = false;
	context->error = 0;
	return rc;
}

static int bootlnx_validate(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const ipcbus_value *map;
	const char *kernel, *initrd, *dtb, *commandline;
	bool use_initrd, use_dtb;
	linux_boot_config config;
	char error[LINUX_BOOT_ERROR_MAX] = "";

	(void)s;
	if (count != 1 || ipcbus_value_type(args[0].value) != IPCBUS_TYPE_MAP) {
		errno = EINVAL;
		return -1;
	}
	map = args[0].value;
	kernel = ipcbus_value_as_string(ipcbus_value_get(map, "kernel"), NULL);
	initrd = ipcbus_value_as_string(ipcbus_value_get(map, "initrd"), NULL);
	dtb = ipcbus_value_as_string(ipcbus_value_get(map, "dtb"), NULL);
	commandline = ipcbus_value_as_string(ipcbus_value_get(map, "commandline"), NULL);
	if (!kernel || !initrd || !dtb || !commandline ||
	    !ipcbus_value_as_bool(ipcbus_value_get(map, "use_initrd"), &use_initrd) ||
	    !ipcbus_value_as_bool(ipcbus_value_get(map, "use_dtb"), &use_dtb)) {
		errno = EINVAL;
		return -1;
	}
	linux_boot_config_init(&config);
	config.use_initrd = use_initrd;
	config.use_dtb = use_dtb;
	/* The result is the message the C program shows, empty when all is well. */
	if (linux_boot_privilege(error, sizeof(error)) == 0 &&
	    linux_boot_set_paths(&config, kernel, initrd, error, sizeof(error)) == 0 &&
	    linux_boot_set_dtb(&config, dtb, error, sizeof(error)) == 0 &&
	    linux_boot_set_commandline(&config, commandline, error, sizeof(error)) == 0 &&
	    linux_boot_validate(&config, error, sizeof(error)) == 0)
		error[0] = 0;
	result->value = ipcbus_value_string(error);
	return result->value ? 0 : -1;
}

static const script_api bootlnx_apis[] = {
	{"bootlnx.boot", "ssssbb", '-', bootlnx_boot},
	{"bootlnx.poll", "", 'v', bootlnx_poll},
	{"bootlnx.validate", "v", 'v', bootlnx_validate},
};

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct bootlnx_context *context;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !host->watch_fd || !host->unwatch_fd) {
		errno = EINVAL;
		return -1;
	}
	context = calloc(1, sizeof(*context));
	if (!context)
		return -1;
	context->bus = -1;
	context->bus = ipcbus_create();
	context->host = host;
	if (context->bus < 0 ||
	    host->register_apis(host->ctx, bootlnx_apis,
			    sizeof(bootlnx_apis) / sizeof(*bootlnx_apis), context) < 0 ||
	    host->watch_fd(host->ctx, context->bus,
		    POLLIN | POLLERR | POLLHUP, "bootlnx.bus_ready", NULL,
		    &context->watch) < 0) {
		int saved = errno;

		bootlnx_fini(context);
		errno = saved;
		return -1;
	}
	if (fini_out)
		*fini_out = bootlnx_fini;
	if (opaque_out)
		*opaque_out = context;
	return 0;
}
