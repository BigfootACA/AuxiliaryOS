/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.bootmenu. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/i18n.h>
#include <gui/lvgl-material.h>
#include <ipcbus.h>
#include <bootmenu-private.h>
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
	bool entries_changed;
	bool boot_pending;
	bool boot_done;
	int boot_error;
	int boot_status;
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
	if (message && message->type == IPCBUS_MSG_CHANGED && opaque)
		((struct bootm_native_context *)opaque)->entries_changed = true;
}

static void bootm_boot_done(int bus, int async, const ipcbus_message *message,
	void *opaque)
{
	struct bootm_native_context *context = opaque;

	(void)bus;
	(void)async;
	if (!context || !message)
		return;
	context->boot_pending = false;
	context->boot_done = true;
	context->boot_status = message->status;
	context->boot_error = message->error ? message->error :
		(message->status < 0 ? -message->status : 0);
}

static int bootm_poll(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	struct bootm_native_context *context = script_app_data(s);
	ipcbus_value *reply;
	bool changed, done;
	int error, status;

	(void)args;
	if (!context || count) {
		errno = EINVAL;
		return -1;
	}
	if (ipcbus_poll(context->bus, 0) < 0)
		return -1;
	changed = context->entries_changed;
	done = context->boot_done;
	error = context->boot_error;
	status = context->boot_status;
	context->entries_changed = false;
	context->boot_done = false;
	reply = ipcbus_value_map();
	if (!reply || ipcbus_value_set(reply, "entries_changed",
			ipcbus_value_bool(changed)) < 0 ||
	    ipcbus_value_set(reply, "boot_done", ipcbus_value_bool(done)) < 0 ||
	    ipcbus_value_set(reply, "boot_error", ipcbus_value_int(error)) < 0 ||
	    ipcbus_value_set(reply, "boot_status", ipcbus_value_int(status)) < 0) {
		ipcbus_value_free(reply);
		errno = ENOMEM;
		return -1;
	}
	result->value = reply;
	return 0;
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
	ipcbus_result reply = {0};
	bootmenu_list list = {0};
	ipcbus_value *value;
	int saved;

	(void)s;
	(void)args;
	(void)count;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	if (ipcbus_read_property(bus, BOOTMGR_BUS_PATH, BOOTMGR_ENTRIES,
		&reply) < 0 || reply.status < 0 ||
	    bootmenu_wire_read(reply.value, NULL, &list) < 0) {
		saved = errno ? errno : (reply.status < 0 ? -reply.status : EPROTO);
		ipcbus_result_release(bus, &reply);
		bootmenu_list_clear(&list);
		ipcbus_destroy(bus);
		errno = saved;
		return -1;
	}
	value = script_tree_import(reply.value);
	ipcbus_result_release(bus, &reply);
	bootmenu_list_clear(&list);
	if (!value) {
		saved = errno ? errno : ENOMEM;
		ipcbus_destroy(bus);
		errno = saved;
		return -1;
	}
	result->value = value;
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
	bootmenu_list list = {0};

	(void)s;
	(void)args;
	(void)count;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = ipcbus_read_property(bus, BOOTMGR_BUS_PATH, BOOTMGR_ENTRIES, &reply);
	if (rc == 0 && reply.status >= 0 &&
	    bootmenu_wire_read(reply.value, NULL, &list) == 0)
		val = script_tree_import(reply.value);
	if (rc < 0 || reply.status < 0 || !val) {
		int saved = errno ? errno : (reply.status < 0 ? -reply.status : EPROTO);
		ipcbus_result_release(bus, &reply);
		bootmenu_list_clear(&list);
		ipcbus_destroy(bus);
		errno = saved;
		return -1;
	}
	ipcbus_result_release(bus, &reply);
	bootmenu_list_clear(&list);
	ipcbus_destroy(bus);
	result->value = val;
	return 0;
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
	struct bootm_native_context *context = script_app_data(s);
	int rc;
	ipcbus_writer w;

	(void)s;
	(void)result;
	if (!context || count != 1 || context->boot_pending)
	{
		errno = context ? EBUSY : EINVAL;
		return -1;
	}
	id = ipcbus_value_as_string(args[0].value, NULL);
	if (!id || !id[0]) {
		errno = EINVAL;
		return -1;
	}
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "id");
	ipcbus_write_string(&w, id);
	ipcbus_write_map_end(&w);
	if (w.error) {
		rc = -w.error;
		errno = w.error;
	} else {
		ipcbus_set_timeout(context->bus, -1);
		rc = ipcbus_call_method_async_writer(context->bus, BOOTMGR_BUS_PATH,
			"Boot", &w, 0, bootm_boot_done, context);
		ipcbus_set_timeout(context->bus, 0);
	}
	ipcbus_writer_fini(&w);
	if (rc < 0)
		return -1;
	context->boot_pending = true;
	context->boot_done = false;
	context->boot_error = 0;
	context->boot_status = 0;
	return rc;
}

static const script_api bootm_apis[] = {
	{"bootm.list", "", 'v', bootm_list},
	{"bootm.poll", "", 'v', bootm_poll},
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
	context->bus = -1;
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
		BOOTMGR_BUS_PATH, BOOTMGR_ENTRIES, bootm_entries_event, context);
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
