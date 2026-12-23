/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.bootmenu. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/i18n.h>
#include <gui/lvgl-material.h>
#include <ipcbus.h>
#include <script/script.h>
#include <item-manager.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>

#define BOOTMGR_BUS_PATH "/system/bootmgr"

struct bootm_native_context {
	int bus;
	int property_watch;
	uint64_t fd_watch;
	const struct aux_app_native_host *host;
};

static void bootm_native_fini(void *opaque)
{
	struct bootm_native_context *context = opaque;

	if (!context)
		return;
	if (context->host && context->fd_watch && context->host->unwatch_fd)
		(void)context->host->unwatch_fd(context->host->ctx, context->fd_watch);
	if (context->property_watch >= 0)
		(void)ipcbus_close(context->property_watch);
	if (context->bus >= 0)
		ipcbus_destroy(context->bus);
	free(context);
}

static void bootm_entries_event(int bus, int sub,
	const ipcbus_message *message, void *opaque)
{
	(void)bus;
	(void)sub;
	(void)message;
	(void)opaque;
}

static int bootm_poll(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	struct bootm_native_context *context = script_app_data(s);

	(void)args;
	(void)result;
	if (!context || count) {
		errno = EINVAL;
		return -1;
	}
	return ipcbus_poll(context->bus, 0) < 0 ? -1 : 0;
}

static void bootm_manager_clicked(lv_event_t *event)
{
	struct bootm_native_context *context = lv_event_get_user_data(event);
	lv_obj_t *button = lv_event_get_current_target(event);

	if (context && context->bus >= 0)
		(void)boot_item_manager_open(lv_obj_get_screen(button), context->bus);
}

static lv_obj_t *bootm_manager_factory(lv_obj_t *parent, const char *tag,
	void *opaque)
{
	struct bootm_native_context *context = opaque;
	lv_obj_t *button;

	(void)tag;
	button = aux_m3_button(parent, AUX_M3_BUTTON_OUTLINED, NULL,
		_("Manage boot items"));
	if (button)
		lv_obj_add_event_cb(button, bootm_manager_clicked, LV_EVENT_CLICKED,
			context);
	return button;
}

static int bootm_call_value(int bus, const char *method,
	const ipcbus_value *arguments, ipcbus_value **value)
{
	ipcbus_result reply = { .timeout_ms = 10000 };
	int rc, saved;

	rc = ipcbus_call_method(bus, BOOTMGR_BUS_PATH, method,
		(ipcbus_value *)arguments, &reply);
	if (rc < 0)
		return -1;
	if (reply.status < 0) {
		saved = -reply.status;
		ipcbus_result_release(bus, &reply);
		errno = saved;
		return -1;
	}
	*value = ipcbus_view_type(reply.value) == IPCBUS_TYPE_NULL ?
		ipcbus_value_null() : script_tree_import(reply.value);
	saved = errno;
	ipcbus_result_release(bus, &reply);
	if (!*value) {
		errno = saved ? saved : ENOMEM;
		return -1;
	}
	return 0;
}

static int bootm_read_items(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	int bus;

	(void)s;
	(void)args;
	(void)count;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	if (bootm_call_value(bus, "ReadItems", NULL, &result->value) < 0) {
		int saved = errno;
		ipcbus_destroy(bus);
		errno = saved;
		return -1;
	}
	ipcbus_destroy(bus);
	return 0;
}

static int bootm_update_items(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	ipcbus_value *request;
	int bus, rc, saved;

	(void)s;
	(void)result;
	if (count != 2 || !(request = ipcbus_value_map())) {
		errno = count == 2 ? ENOMEM : EINVAL;
		return -1;
	}
	if (ipcbus_value_set(request, "original", script_tree_clone(args[0].value)) < 0 ||
	    ipcbus_value_set(request, "item", script_tree_clone(args[1].value)) < 0) {
		saved = errno ? errno : ENOMEM;
		ipcbus_value_free(request);
		errno = saved;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0) {
		saved = errno;
		ipcbus_value_free(request);
		errno = saved;
		return -1;
	}
	rc = bootm_call_value(bus, "UpdateItems", request, &result->value);
	saved = errno;
	ipcbus_value_free(request);
	ipcbus_destroy(bus);
	if (rc < 0)
		errno = saved;
	return rc;
}

static int bootm_next(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const char *id;
	ipcbus_value *request;
	int bus, rc, saved;

	(void)s;
	(void)result;
	id = count == 1 ? ipcbus_value_as_string(args[0].value, NULL) : NULL;
	if (!id || !id[0] || !(request = ipcbus_value_map())) {
		errno = id && id[0] ? ENOMEM : EINVAL;
		return -1;
	}
	if (ipcbus_value_set(request, "id", ipcbus_value_string(id)) < 0) {
		saved = errno ? errno : ENOMEM;
		ipcbus_value_free(request);
		errno = saved;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0) {
		saved = errno;
		ipcbus_value_free(request);
		errno = saved;
		return -1;
	}
	rc = bootm_call_value(bus, "SetNextBoot", request, &result->value);
	saved = errno;
	ipcbus_value_free(request);
	ipcbus_destroy(bus);
	if (rc < 0)
		errno = saved;
	return rc;
}

static int bootm_continue(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	ipcbus_result reply = { .timeout_ms = 5000 };
	int bus, rc;

	(void)s;
	(void)args;
	(void)count;
	(void)result;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = ipcbus_call_method(bus, "/desktop/session", "Continue", NULL, &reply);
	if (rc == 0 && reply.status < 0) {
		errno = -reply.status;
		rc = -1;
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_destroy(bus);
	return rc;
}

static int bootm_cancel_autoboot(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	ipcbus_result reply = {.timeout_ms = 5000};
	int bus, rc;

	(void)s;
	(void)args;
	(void)result;
	if (count) {
		errno = EINVAL;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = ipcbus_call_method(bus, BOOTMGR_BUS_PATH, "CancelAutoboot",
		NULL, &reply);
	if (rc == 0 && reply.status < 0) {
		errno = -reply.status;
		rc = -1;
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_destroy(bus);
	return rc;
}

static int bootm_list(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int bus, rc;
	ipcbus_result reply = {.timeout_ms = 3000};
	ipcbus_value *val = NULL;

	(void)s;
	(void)args;
	(void)count;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = ipcbus_read_property(bus, BOOTMGR_BUS_PATH, "entries", &reply);
	if (rc == 0 && reply.status >= 0)
		val = script_tree_import(reply.value);
	ipcbus_result_release(bus, &reply);
	if (!val) {
		memset(&reply, 0, sizeof(reply));
		reply.timeout_ms = 3000;
		rc = ipcbus_call_method(bus, BOOTMGR_BUS_PATH, "ReadItems",
					NULL, &reply);
		if (rc == 0 && reply.status >= 0)
			val = script_tree_import(reply.value);
		ipcbus_result_release(bus, &reply);
	}
	ipcbus_destroy(bus);
	result->value = val ? val : ipcbus_value_array();
	return result->value ? 0 : -1;
}

static int bootm_rescan(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int bus, rc;
	ipcbus_result reply = {.timeout_ms = 5000};

	(void)s;
	(void)args;
	(void)count;
	(void)result;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = ipcbus_call_method(bus, BOOTMGR_BUS_PATH, "Rescan", NULL, &reply);
	if (rc == 0 && reply.status < 0) {
		errno = -reply.status;
		rc = -1;
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_destroy(bus);
	return rc;
}

static int bootm_boot(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *id;
	int bus, rc;
	ipcbus_writer w;
	ipcbus_result reply = {.timeout_ms = 10000};

	(void)s;
	(void)count;
	(void)result;
	id = ipcbus_value_as_string(args[0].value, NULL);
	if (!id || !id[0]) {
		errno = EINVAL;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "id");
	ipcbus_write_string(&w, id);
	ipcbus_write_map_end(&w);
	rc = ipcbus_call_method_writer(bus, BOOTMGR_BUS_PATH, "Boot",
				       &w, &reply);
	ipcbus_writer_fini(&w);
	if (rc == 0 && reply.status < 0) {
		errno = -reply.status;
		rc = -1;
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_destroy(bus);
	return rc;
}

static const script_api bootm_apis[] = {
	{"bootm.list", "", 'v', bootm_list},
	{"bootm.poll", "", '-', bootm_poll},
	{"bootm.rescan", "", '-', bootm_rescan},
	{"bootm.boot", "s", '-', bootm_boot},
	{"bootm.items", "", 'v', bootm_read_items},
	{"bootm.update_items", "vv", '-', bootm_update_items},
	{"bootm.next", "s", '-', bootm_next},
	{"bootm.continue", "", '-', bootm_continue},
	{"bootm.cancel_autoboot", "", '-', bootm_cancel_autoboot},
};

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct bootm_native_context *context;
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !host->register_widget || !host->watch_fd ||
	    !host->unwatch_fd) {
		errno = EINVAL;
		return -1;
	}
	context = calloc(1, sizeof(*context));
	if (!context)
		return -1;
	context->bus = ipcbus_create();
	context->property_watch = -1;
	context->host = host;
	if (context->bus < 0) {
		free(context);
		return -1;
	}
	if (host->register_apis(host->ctx, bootm_apis,
		 sizeof(bootm_apis) / sizeof(*bootm_apis), context) < 0 ||
	    host->register_widget(host->ctx, "boot_item_manager",
		 bootm_manager_factory, context) < 0) {
		int saved = errno;
		bootm_native_fini(context);
		errno = saved;
		return -1;
	}
	context->property_watch = ipcbus_watch_property(context->bus,
		BOOTMGR_BUS_PATH, "entries", bootm_entries_event, context);
	if (context->property_watch < 0 ||
		host->watch_fd(host->ctx, context->bus, POLLIN | POLLERR | POLLHUP,
			"bootm.entries_changed", NULL, &context->fd_watch) < 0) {
		int saved = errno;
		bootm_native_fini(context);
		errno = saved;
		return -1;
	}
	if (fini_out)
		*fini_out = bootm_native_fini;
	if (opaque_out)
		*opaque_out = context;
	return 0;
}
