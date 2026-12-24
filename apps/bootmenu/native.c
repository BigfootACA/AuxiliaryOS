/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.bootmenu. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/i18n.h>
#include <gui/lvgl-material.h>
#include <gui/lvgl-window.h>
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
	int64_t boot_status;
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
	context->boot_status = 0;
	context->boot_error = message->error ? message->error :
		(message->status < 0 ? -message->status : 0);
	if (!context->boot_error)
		(void)ipcbus_view_int(ipcbus_view_get(message->value, "status"),
			&context->boot_status);
}

static int bootm_poll(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	struct bootm_native_context *context = script_call_data(s);
	ipcbus_value *reply;
	bool changed, done;
	int error;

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
	context->entries_changed = false;
	context->boot_done = false;
	reply = ipcbus_value_map();
	if (!reply || ipcbus_value_set(reply, "entries_changed",
			ipcbus_value_bool(changed)) ||
	    ipcbus_value_set(reply, "boot_done", ipcbus_value_bool(done)) ||
	    ipcbus_value_set(reply, "boot_error",
			ipcbus_value_string(error ? strerror(error) : "")) ||
	    ipcbus_value_set(reply, "boot_status",
			ipcbus_value_int(context->boot_status))) {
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
	/* Without a touch screen the volume keys are all there is. */
	(void)aux_lv_window_set_map_volume_keys(
		aux_lv_window_for_display(lv_obj_get_display(parent)), true);
	button = aux_m3_button(parent, AUX_M3_BUTTON_OUTLINED, NULL, _("Manage"));
	if (button)
		lv_obj_add_event_cb(button, bootm_manager_clicked, LV_EVENT_CLICKED,
			context);
	return button;
}

static int bootm_call(int bus, const char *method, const char *id)
{
	ipcbus_result reply = { .timeout_ms = 5000 };
	ipcbus_value *request = NULL;
	int rc, saved;

	if (id && (!(request = ipcbus_value_map()) ||
		   ipcbus_value_set(request, "id", ipcbus_value_string(id)))) {
		ipcbus_value_free(request);
		errno = ENOMEM;
		return -1;
	}
	rc = ipcbus_call_method(bus, BOOTMGR_BUS_PATH, method, request, &reply);
	if (rc == 0 && reply.status < 0) {
		errno = -reply.status;
		rc = -1;
	}
	saved = errno;
	ipcbus_result_release(bus, &reply);
	ipcbus_value_free(request);
	errno = saved;
	return rc;
}

static int bootm_next(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	int bus, rc, saved;

	(void)s;
	(void)count;
	(void)result;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = bootm_call(bus, "SetNextBoot", ipcbus_value_as_string(args[0].value, NULL));
	saved = errno;
	ipcbus_destroy(bus);
	errno = saved;
	return rc;
}

static int bootm_rescan(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int bus, rc, saved;

	(void)s;
	(void)args;
	(void)count;
	(void)result;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = bootm_call(bus, "Rescan", NULL);
	saved = errno;
	ipcbus_destroy(bus);
	errno = saved;
	return rc;
}

static ipcbus_value *bootm_entry_value(const bootmenu_entry *entry)
{
	ipcbus_value *item = ipcbus_value_map();

	if (!item ||
	    ipcbus_value_set(item, "id", ipcbus_value_string(entry->id)) ||
	    ipcbus_value_set(item, "parent", ipcbus_value_string(entry->parent)) ||
	    ipcbus_value_set(item, "title", ipcbus_value_string(entry->title)) ||
	    ipcbus_value_set(item, "detail", ipcbus_value_string(entry->detail)) ||
	    ipcbus_value_set(item, "badge", ipcbus_value_string(entry->badge[0] ?
			entry->badge : entry->backend)) ||
	    ipcbus_value_set(item, "action", ipcbus_value_int(entry->action)) ||
	    ipcbus_value_set(item, "bad", ipcbus_value_bool(entry->bad))) {
		ipcbus_value_free(item);
		return NULL;
	}
	return item;
}

/* The published entries after the same policy the C menu applies to them. */
static ipcbus_value *bootm_view(bootmenu_list *list, script_value *args)
{
	const char *order = ipcbus_value_as_string(args[0].value, NULL);
	const char *hidden = ipcbus_value_as_string(args[1].value, NULL);
	const char *next = ipcbus_value_as_string(args[2].value, NULL);
	bootmenu_view_policy cli = {
		.order = order[0] ? order : NULL,
		.hidden = hidden[0] ? hidden : NULL,
		.next_id = next[0] ? next : NULL,
		.next_once = next[0], .next_cli = next[0],
	};
	bootmenu_view_policy merged = {0};
	ipcbus_value *view, *entries;

	bootmenu_view_policy_merge(&merged, &cli, &(bootmenu_view_policy){
		.order = list->order[0] ? list->order : NULL,
		.hidden = list->hidden[0] ? list->hidden : NULL,
		.next_id = list->next_id[0] ? list->next_id : NULL,
	});
	bootmenu_view_apply(list, &merged);
	view = ipcbus_value_map();
	entries = ipcbus_value_array();
	if (!view || !entries ||
	    ipcbus_value_set(view, "next_id", ipcbus_value_string(
			merged.next_id ? merged.next_id : "")))
		goto failed;
	for (size_t index = 0; index < list->count; index++) {
		ipcbus_value *item = bootm_entry_value(&list->entries[index]);

		/* The array takes the item over, also when it cannot. */
		if (!item || ipcbus_value_append(entries, item))
			goto failed;
	}
	if (ipcbus_value_set(view, "entries", entries)) {
		entries = NULL;
		goto failed;
	}
	return view;
failed:
	ipcbus_value_free(entries);
	ipcbus_value_free(view);
	errno = ENOMEM;
	return NULL;
}

static int bootm_list(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int bus, saved = 0;
	ipcbus_result reply = {.timeout_ms = 3000};
	bootmenu_list list = {0};

	(void)s;
	(void)count;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	if (ipcbus_read_property(bus, BOOTMGR_BUS_PATH, BOOTMGR_ENTRIES, &reply) < 0)
		saved = errno;
	else if (reply.status < 0)
		saved = -reply.status;
	else if (bootmenu_wire_read(reply.value, NULL, &list) < 0 ||
		 !(result->value = bootm_view(&list, args)))
		saved = errno;
	ipcbus_result_release(bus, &reply);
	bootmenu_list_clear(&list);
	ipcbus_destroy(bus);
	if (saved) {
		errno = saved;
		return -1;
	}
	return 0;
}

static int bootm_boot(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *id;
	struct bootm_native_context *context = script_call_data(s);
	int rc;
	ipcbus_writer w;

	(void)s;
	(void)result;
	if (!context || count != 1 || context->boot_pending) {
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
	{"bootm.list", "sss", 'v', bootm_list},
	{"bootm.poll", "", 'v', bootm_poll},
	{"bootm.rescan", "", '-', bootm_rescan},
	{"bootm.boot", "s", '-', bootm_boot},
	{"bootm.next", "s", '-', bootm_next},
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
		BOOTMGR_BUS_PATH, BOOTMGR_ENTRIES, bootm_entries_event, context);
	if (context->property_watch < 0 ||
		host->watch_fd(host->ctx, context->bus, POLLIN | POLLERR | POLLHUP,
			"bootm.bus_ready", NULL, &context->fd_watch) < 0) {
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
