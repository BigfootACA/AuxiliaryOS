/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native model bridge for the settings XML application: the C version's models and service clients. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/bus.h>
#include <gui/file-chooser.h>
#include <gui/form-factor.h>
#include <gui/i18n.h>
#include <gui/lvgl-material.h>
#include <gui/lvgl-window.h>
#include <gui/shell-prefs.h>
#include <gui/theme-pack.h>
#include <gui/wallpaper-client.h>
#include <gui/window-client.h>
#include <gui/wm-client.h>
#include <ipcbus.h>
#include <linux/input-event-codes.h>
#include <lvgl.h>
#include <poll.h>
#include <script/script.h>
#include <backlight.h>
#include <bluetooth.h>
#include <datetime.h>
#include <errors.h>
#include <live-information.h>
#include <pin-keys.h>
#include <preferences.h>
#include <services.h>
#include <usb-gadget.h>
#include <vibration.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* The pages the native side has to know about; the script owns the others. */
enum settings_view {
	VIEW_OTHER,
	VIEW_PIN,
	VIEW_CUTOUT,
	VIEW_INPUT,
	VIEW_WIFI_PASSWORD,
	VIEW_VIBRATION,
	VIEW_BLUETOOTH,
	VIEW_USB,
};

#define USB_FUNCTION_MAX 16U
#define USB_NAME_MAX 64U
#define PAIRING_MAX 16U
#define PAIRING_CANCEL_MS 3000

struct pairing {
	char adapter[128];
	int64_t handle;
	int64_t connection;
	bool notify;
};

struct pairing_cancel {
	struct settings_state *state;
	struct pairing pairings[PAIRING_MAX];
	size_t count;
};

struct settings_state {
	const struct aux_app_native_host *host;
	shell_prefs prefs;
	settings_live_information information;
	settings_menu menu;
	settings_bluetooth bluetooth;
	settings_pin_entry pin;
	settings_cutout_entry cutout;
	settings_wifi_ap selected_ap;
	settings_gadget usb;
	gui_file_chooser_call *chooser;
	/* Chosen USB functions by name: the service may reorder its list at any time. */
	char functions[USB_FUNCTION_MAX][USB_NAME_MAX];
	size_t function_count;
	bool editing_functions;
	bool read_only;
	bool removable;
	int image_fd;
	char image_path[GUI_FILE_CHOOSER_PATH_MAX];
	char status[128];
	char socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	enum settings_view view;
	uint32_t window_id;
	uint32_t output;
	uint32_t output_dpi;
	uint64_t output_generation;
	bool output_known;
	bool pin_unavailable;
	/* The page on screen asks the user to confirm a pairing or a USB trial. */
	bool confirming;
	bool prefs_dirty;
	uint64_t bus_watch;
	uint64_t bluetooth_watch;
	uint64_t usb_watch;
	uint64_t window_watch;
	int bluetooth_subscription;
	bool ime_visible;
	bool keep_status;
	/* The chooser open now was asked for a file to write. */
	bool chooser_writable;
	/* Why a pairing could not be ended; written by the thread that tried. */
	int cancel_error;
};

static bool settings_foreground = true;
static bool build_failed;
/* Too large for the stack; only the UI thread lists the packs. */
static aux_theme_pack_info packs[AUX_THEME_PACK_MAX];

static void emit(struct settings_state *state, const char *what)
{
	if (state->host->emit_event)
		(void)state->host->emit_event(state->host->ctx, "settings.native", "settings",
			"native", what);
}

/* Names from the air and from firmware need not be UTF-8, which the bus insists on. */
static ipcbus_value *string_value(const char *text)
{
	const unsigned char *in = (const unsigned char *)(text ? text : "");
	size_t length = strlen((const char *)in), used = 0;
	char *out = malloc(length * 3U + 1U);
	ipcbus_value *value;

	if (!out)
		return NULL;
	for (size_t i = 0; i < length;) {
		unsigned char first = in[i];
		size_t size = first < 0x80U ? 1U : first >= 0xc2U && first <= 0xdfU ? 2U :
			(first & 0xf0U) == 0xe0U ? 3U : first >= 0xf0U && first <= 0xf4U ? 4U : 0U;
		bool valid = size && size <= length - i;

		for (size_t k = 1; valid && k < size; k++)
			valid = (in[i + k] & 0xc0U) == 0x80U;
		if (valid && ((first == 0xe0U && in[i + 1] < 0xa0U) ||
		    (first == 0xedU && in[i + 1] > 0x9fU) ||
		    (first == 0xf0U && in[i + 1] < 0x90U) ||
		    (first == 0xf4U && in[i + 1] > 0x8fU)))
			valid = false;
		if (valid) {
			memcpy(out + used, in + i, size);
			used += size;
			i += size;
		} else {
			memcpy(out + used, "\xEF\xBF\xBD", 3U);
			used += 3U;
			i++;
		}
	}
	out[used] = 0;
	value = ipcbus_value_string(out);
	free(out);
	return value;
}

static ipcbus_value *new_map(void)
{
	ipcbus_value *map = ipcbus_value_map();

	if (!map)
		build_failed = true;
	return map;
}

static ipcbus_value *new_array(void)
{
	ipcbus_value *array = ipcbus_value_array();

	if (!array)
		build_failed = true;
	return array;
}

/* Takes the value, also when it cannot be stored. */
static void set_field(ipcbus_value *map, const char *key, ipcbus_value *value)
{
	if (!map || !value || ipcbus_value_set(map, key, value) < 0) {
		ipcbus_value_free(value);
		build_failed = true;
	}
}

static void append(ipcbus_value *array, ipcbus_value *value)
{
	if (!array || !value || ipcbus_value_append(array, value) < 0) {
		ipcbus_value_free(value);
		build_failed = true;
	}
}

static void put_s(ipcbus_value *map, const char *key, const char *text)
{
	set_field(map, key, string_value(text));
}

static void put_i(ipcbus_value *map, const char *key, int64_t value)
{
	set_field(map, key, ipcbus_value_int(value));
}

static void put_b(ipcbus_value *map, const char *key, bool value)
{
	set_field(map, key, ipcbus_value_bool(value));
}

static void status_error(struct settings_state *state, const char *operation, int error)
{
	snprintf(state->status, sizeof(state->status), "%s failed: %s",
		operation, strerror(error ? error : EIO));
}

/* A pairing that could not be ended is told on the next look at the page. */
static void pairing_report(struct settings_state *state)
{
	int error = __atomic_exchange_n(&state->cancel_error, 0, __ATOMIC_ACQ_REL);

	if (error)
		status_error(state, _("Cancel pairing"), error);
}

static int save_prefs(void *opaque, const shell_prefs *prefs)
{
	shell_prefs saved = *prefs;
	gui_wallpaper_state wallpaper;
	int bus;

	(void)opaque;
	if ((bus = gui_bus()) >= 0 && gui_wallpaper_read(bus, &wallpaper) == 0 &&
	    !wallpaper.image)
		saved.wallpaper = wallpaper.preset;
	return shell_prefs_save(&saved, NULL);
}

static const settings_preferences_ops preference_ops = {
	.save = save_prefs,
};

static int commit(struct settings_state *state, const shell_prefs *previous)
{
	int result = settings_preferences_commit(&state->prefs, previous, &preference_ops,
		NULL, state->status, sizeof(state->status));

	if (result == 0)
		state->status[0] = 0;
	return result;
}

/* Another program may have changed them; a failed read keeps what is known. */
static void reload_prefs(struct settings_state *state)
{
	shell_prefs fresh;
	gui_wallpaper_state wallpaper;
	int bus;

	shell_prefs_init(&fresh);
	if (shell_prefs_load(&fresh, NULL) == 0)
		state->prefs = fresh;
	if ((bus = gui_bus()) >= 0 && gui_wallpaper_read(bus, &wallpaper) == 0)
		state->prefs.wallpaper = wallpaper.image ?
			SHELL_PREFS_WALLPAPER_AUTO : wallpaper.preset;
}

static void watch(struct settings_state *state, uint64_t *id, int fd, const char *callback)
{
	if (!*id && fd >= 0 && state->host->watch_fd &&
	    state->host->watch_fd(state->host->ctx, fd, POLLIN | POLLERR | POLLHUP,
		    callback, NULL, id) < 0)
		*id = 0;
}

static void unwatch(struct settings_state *state, uint64_t *id)
{
	if (*id && state->host->unwatch_fd)
		(void)state->host->unwatch_fd(state->host->ctx, *id);
	*id = 0;
}

static aux_lv_window *app_window(struct settings_state *state)
{
	lv_obj_t *screen = state->host->screen ? state->host->screen(state->host->ctx) : NULL;

	return screen ? aux_lv_window_for_display(lv_obj_get_display(screen)) : NULL;
}

static int set_secure_input(struct settings_state *state, bool secure)
{
	aux_lv_window *window = app_window(state);

	if (!window)
		return errno = ENODEV, -1;
	return aux_lv_window_set_secure_input(window, secure);
}

/* Set before the page shows its buttons, so none of them takes injected input. */
static void set_confirming(struct settings_state *state, bool confirming)
{
	state->confirming = confirming;
	(void)set_secure_input(state, confirming || state->view == VIEW_WIFI_PASSWORD ||
		state->view == VIEW_PIN);
}

/*
 * Brightness, density and the window manager's socket are those of the output the
 * window is on now, so every use looks and follows the window when that changed.
 */
static int output_sync(struct settings_state *state)
{
	aux_lv_window *window = app_window(state);
	gui_window_client *client = window ? aux_lv_window_client(window) : NULL;
	gui_window_caps caps;
	uint64_t generation;
	uint32_t output;

	if (!client || !client->caps_valid)
		return errno = ENODEV, -1;
	output = client->caps.output_index;
	/* The window's caps are from when it opened; the output tells its current generation. */
	if (!gui_window_output_caps(output, &caps))
		generation = caps.output_generation;
	else if (state->output_known && output == state->output)
		return 0;
	else
		generation = client->caps.output_generation;
	if (state->output_known && output == state->output && generation == state->output_generation)
		return 0;
	/* A keyboard shown by the old output's window manager moves to the new one. */
	if (state->ime_visible)
		(void)gui_wm_client_ime_hide(state->socket_path, state->window_id);
	state->output = output;
	state->output_generation = generation;
	state->output_known = true;
	if (settings_preferences_wm_socket(output, NULL, state->socket_path,
		    sizeof(state->socket_path)) < 0)
		state->socket_path[0] = 0;
	if (state->ime_visible && (!state->socket_path[0] ||
	    gui_wm_client_ime_show(state->socket_path, state->window_id) < 0))
		state->ime_visible = false;
	if (gui_window_output_dpi(output, &state->output_dpi) < 0)
		state->output_dpi = 0;
	/* Apply the stored brightness; a missing panel is not an error at startup. */
	if (settings_backlight_apply_output(output, state->prefs.brightness) < 0)
		(void)settings_backlight_apply(NULL, state->prefs.brightness);
	return 0;
}

/* The textarea of a named text field; its contents never pass through the script. */
static lv_obj_t *field_input(struct settings_state *state, const char *name)
{
	return state->host->find_widget ?
		aux_m3_text_field_input(state->host->find_widget(state->host->ctx, name)) : NULL;
}

/* The shell's keyboard types injected keys, which pages with secure input refuse. */
static void field_keyboard(struct settings_state *state, const char *name,
	const char *container, lv_keyboard_mode_t mode)
{
	lv_obj_t *input = field_input(state, name), *parent, *keyboard;

	if (!input || !(parent = state->host->find_widget(state->host->ctx, container)))
		return;
	for (uint32_t i = 0; i < lv_obj_get_child_count(parent); i++)
		if (lv_obj_has_class(lv_obj_get_child(parent, (int32_t)i), &lv_keyboard_class))
			return;
	if (!(keyboard = lv_keyboard_create(parent)))
		return;
	lv_obj_set_size(keyboard, LV_PCT(100), aux_m3_dp(186));
	lv_keyboard_set_mode(keyboard, mode);
	lv_keyboard_set_textarea(keyboard, input);
}

/* Scrubs a typed secret out of its textarea, hidden or not. */
static void wipe_field(struct settings_state *state, const char *name)
{
	lv_obj_t *input = field_input(state, name);
	char *text;

	if (!input)
		return;
	if (lv_textarea_get_password_mode(input)) {
		lv_textarea_wipe_password(input);
		return;
	}
	text = (char *)lv_textarea_get_text(input);
	if (text && text[0]) {
		explicit_bzero(text, strlen(text));
		lv_textarea_set_text(input, "");
	}
}

/* The C version shows the on-screen keyboard while a number is being entered. */
static void sync_ime(struct settings_state *state)
{
	bool wanted = (settings_pin_entry_active(&state->pin) ||
		settings_cutout_entry_active(&state->cutout)) &&
		settings_foreground && state->window_id != WINDOW_UAPI_ID_AUTO;

	(void)output_sync(state);
	if (wanted == state->ime_visible || !state->socket_path[0])
		return;
	if (wanted)
		(void)gui_wm_client_ime_show(state->socket_path, state->window_id);
	else
		(void)gui_wm_client_ime_hide(state->socket_path, state->window_id);
	state->ime_visible = wanted;
}

static void usb_clear(struct settings_state *state)
{
	unwatch(state, &state->usb_watch);
	if (state->chooser)
		(void)gui_file_chooser_cancel(state->chooser);
	state->chooser = NULL;
	if (state->image_fd >= 0)
		close(state->image_fd);
	state->image_fd = -1;
	state->image_path[0] = 0;
	state->editing_functions = false;
	state->function_count = 0;
	settings_gadget_close(&state->usb);
}

static void bluetooth_changed(int bus, int subscription, const ipcbus_message *message,
	void *opaque)
{
	(void)bus;
	(void)subscription;
	(void)message;
	(void)opaque;
}

static void bluetooth_stop(struct settings_state *state)
{
	unwatch(state, &state->bluetooth_watch);
	settings_bluetooth_close(&state->bluetooth);
	state->bluetooth_subscription = -1;
}

static void bluetooth_start(struct settings_state *state)
{
	(void)settings_bluetooth_refresh(&state->bluetooth);
	if (state->bluetooth.bus < 0)
		return;
	if (state->bluetooth_subscription < 0)
		state->bluetooth_subscription = ipcbus_watch_properties(state->bluetooth.bus,
			"/system/bluetooth", bluetooth_changed, state);
	watch(state, &state->bluetooth_watch, state->bluetooth.bus, "settings.bluetooth");
}

static void vibration_start(struct settings_state *state)
{
	if (!settings_foreground) {
		errno = EAGAIN;
		return;
	}
	if (settings_vibration_activate() < 0)
		settings_error_message(state->status, sizeof(state->status), _("Vibration"), errno);
}

static enum settings_view view_of(const char *name)
{
	static const struct {
		const char *name;
		enum settings_view view;
	} views[] = {
		{"pin", VIEW_PIN}, {"cutout", VIEW_CUTOUT}, {"input", VIEW_INPUT},
		{"wifi_password", VIEW_WIFI_PASSWORD}, {"vibration", VIEW_VIBRATION},
		{"bluetooth", VIEW_BLUETOOTH}, {"usb", VIEW_USB},
	};

	for (size_t i = 0; i < sizeof(views) / sizeof(*views); i++)
		if (!strcmp(views[i].name, name))
			return views[i].view;
	return VIEW_OTHER;
}

/*
 * The PIN buttons are answered here: a digit clicked must not pass through the
 * script any more than one typed. The callbacks outlive nothing they use.
 */
static struct settings_state *pin_owner;

static void pin_clicked(lv_event_t *event);

/* A PIN is only taken with every key answered and the input hidden from others. */
static void begin_pin(struct settings_state *state)
{
	state->pin_unavailable = set_secure_input(state, true) < 0 ||
		settings_pin_keys_wire(state->host->find_widget, state->host->ctx, pin_clicked) < 0;
	if (state->pin_unavailable)
		snprintf(state->status, sizeof(state->status), "%s: %s",
			_("PIN entry is unavailable"), strerror(errno ? errno : ENODEV));
	else
		settings_pin_entry_begin(&state->pin);
}

/* The C page puts intensity and tests side by side unless the window is compact. */
static void vibration_layout(struct settings_state *state)
{
	static const char *const names[] = {"vibration_strength", "vibration_tests"};
	lv_obj_t *columns, *column;
	aux_lv_window *window = app_window(state);
	gui_window_client *client = window ? aux_lv_window_client(window) : NULL;
	gui_window_info info;
	gui_layout_metrics metrics;
	bool wide;

	if (!state->host->find_widget || !client || gui_window_client_get_info(client, &info) < 0 ||
	    !(columns = state->host->find_widget(state->host->ctx, "vibration_active")))
		return;
	(void)output_sync(state);
	wide = gui_layout_measure(info.width, info.height,
		shell_prefs_resolve_dpi(state->prefs.dpi, state->output_dpi), &metrics) == 0 &&
		metrics.width_class != GUI_SIZE_CLASS_COMPACT;
	lv_obj_set_flex_flow(columns, wide ? LV_FLEX_FLOW_ROW : LV_FLEX_FLOW_COLUMN);
	for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
		if (!(column = state->host->find_widget(state->host->ctx, names[i])))
			continue;
		lv_obj_set_width(column, LV_PCT(wide ? 50 : 100));
		lv_obj_set_flex_grow(column, wide ? 1 : 0);
	}
}

static void vibration_resized(lv_event_t *event)
{
	vibration_layout(lv_event_get_user_data(event));
}

/* What leaving one page ends and entering the next starts. */
static void change_view(struct settings_state *state, enum settings_view view)
{
	enum settings_view previous = state->view;

	/* A message lasts until the user moves on, also over the page a finished entry returns to. */
	if (!state->keep_status)
		state->status[0] = 0;
	state->keep_status = false;
	if (previous == view)
		return;
	state->view = view;
	if (previous == VIEW_PIN)
		settings_pin_entry_cancel(&state->pin);
	else if (previous == VIEW_CUTOUT)
		settings_cutout_entry_cancel(&state->cutout);
	else if (previous == VIEW_WIFI_PASSWORD) {
		wipe_field(state, "password");
		explicit_bzero(&state->selected_ap, sizeof(state->selected_ap));
	} else if (previous == VIEW_VIBRATION) {
		lv_obj_t *body = state->host->find_widget ?
			state->host->find_widget(state->host->ctx, "vibration_body") : NULL;

		if (body)
			(void)lv_obj_remove_event_cb(body, vibration_resized);
		settings_vibration_suspend();
	} else if (previous == VIEW_BLUETOOTH) {
		wipe_field(state, "passkey");
		bluetooth_stop(state);
	} else if (previous == VIEW_USB)
		usb_clear(state);
	(void)output_sync(state);
	if (view != VIEW_PIN)
		set_confirming(state, false);
	else
		state->confirming = false;
	if (view == VIEW_WIFI_PASSWORD) {
		field_keyboard(state, "password", "wifi_password_body", LV_KEYBOARD_MODE_TEXT_LOWER);
	} else if (view == VIEW_PIN) {
		begin_pin(state);
	} else if (view == VIEW_CUTOUT) {
		reload_prefs(state);
		settings_cutout_entry_begin(&state->cutout, &state->prefs);
	} else if (view == VIEW_VIBRATION) {
		lv_obj_t *body = state->host->find_widget ?
			state->host->find_widget(state->host->ctx, "vibration_body") : NULL;

		if (body) {
			(void)lv_obj_remove_event_cb(body, vibration_resized);
			(void)lv_obj_add_event_cb(body, vibration_resized, LV_EVENT_SIZE_CHANGED, state);
		}
		vibration_layout(state);
		vibration_start(state);
	} else if (view == VIEW_BLUETOOTH) {
		field_keyboard(state, "passkey", "passkey_box", LV_KEYBOARD_MODE_NUMBER);
		bluetooth_start(state);
	}
	sync_ime(state);
}

static int api_view(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *name = ipcbus_value_as_string(args[0].value, NULL);

	(void)count;
	(void)result;
	if (!state || !name)
		return errno = EINVAL, -1;
	change_view(state, view_of(name));
	return 0;
}

/* The zone, time and date the C pages show. */
static void put_clock(ipcbus_value *map)
{
	char text[64] = "", label[SETTINGS_DATETIME_ZONE_TEXT_MAX] = "";
	time_t now = time(NULL);
	struct tm local;
	int32_t zone = 0;
	bool known = settings_datetime_current_zone(&zone) == 0;

	if (known)
		settings_datetime_zone_label(zone, label, sizeof(label));
	put_b(map, "zone_known", known);
	put_i(map, "zone", zone);
	put_s(map, "zone_label", label);
	if (!localtime_r(&now, &local))
		return;
	if (strftime(text, sizeof(text), "%H:%M:%S", &local))
		put_s(map, "time", text);
	if (strftime(text, sizeof(text), "%Y-%m-%d", &local))
		put_s(map, "date", text);
}

static void get_prefs(struct settings_state *state, ipcbus_value *map)
{
	const shell_prefs *prefs = &state->prefs;
	const settings_idle_lock_option *option;
	const char *pack_name = "";
	size_t count = 0;

	reload_prefs(state);
	option = settings_preferences_idle_lock_option_for_seconds(prefs->idle_lock_sec);
	put_s(map, "mode", shell_prefs_mode_name(prefs->mode));
	put_s(map, "theme", shell_prefs_theme_name(prefs->theme));
	put_s(map, "theme_pack", prefs->theme_pack);
	if (aux_theme_pack_list(packs, AUX_THEME_PACK_MAX, &count) == 0)
		for (size_t i = 0; i < count; i++)
			if (!strcmp(packs[i].id, prefs->theme_pack))
				pack_name = packs[i].name;
	put_s(map, "theme_pack_name", pack_name);
	put_s(map, "nav", shell_prefs_nav_name(prefs->nav));
	put_i(map, "gesture_sensitivity", prefs->gesture_sensitivity);
	put_b(map, "gesture_handle_visible", prefs->gesture_handle_visible);
	put_b(map, "gesture_immersive", prefs->gesture_immersive);
	put_i(map, "gesture_edge_width_dp", prefs->gesture_edge_width_dp);
	put_s(map, "wallpaper", shell_prefs_wallpaper_name(prefs->wallpaper));
	put_i(map, "dpi", shell_prefs_resolve_dpi(prefs->dpi, state->output_dpi));
	put_b(map, "dpi_auto", prefs->dpi == SHELL_PREFS_DPI_AUTO);
	put_i(map, "cutout_x", prefs->cutout_x);
	put_i(map, "cutout_y", prefs->cutout_y);
	put_i(map, "cutout_w", prefs->cutout_w);
	put_i(map, "cutout_h", prefs->cutout_h);
	put_b(map, "lock_enabled", prefs->lock_enabled);
	put_b(map, "pin_configured", prefs->lock_pin_hash[0] != 0);
	put_i(map, "idle_lock_sec", prefs->idle_lock_sec);
	put_b(map, "idle_lock_listed", option != NULL);
	put_s(map, "language", prefs->language);
	put_s(map, "language_label", gui_i18n_locale_label(prefs->language));
	put_i(map, "brightness", prefs->brightness);
	put_i(map, "pointer_speed", prefs->pointer_speed);
	put_b(map, "show_fps", prefs->show_fps);
	put_b(map, "vibration_available", settings_vibration_available());
	put_clock(map);
}

static void get_themes(struct settings_state *state, ipcbus_value *map)
{
	ipcbus_value *items = new_array();
	size_t count = 0;

	reload_prefs(state);
	if (aux_theme_pack_list(packs, AUX_THEME_PACK_MAX, &count) < 0) {
		status_error(state, "Load themes", errno);
		count = 0;
	}
	for (size_t i = 0; i < count; i++) {
		ipcbus_value *item = new_map();

		put_s(item, "id", packs[i].id);
		put_s(item, "name", packs[i].name);
		put_b(item, "selected", !strcmp(packs[i].id, state->prefs.theme_pack));
		append(items, item);
	}
	set_field(map, "items", items);
}

static void get_locales(struct settings_state *state, ipcbus_value *map)
{
	ipcbus_value *items = new_array();

	reload_prefs(state);
	for (size_t i = 0; i < gui_i18n_locale_count(); i++) {
		const gui_i18n_locale_info *locale = gui_i18n_locale_at(i);
		ipcbus_value *item;

		if (!locale)
			continue;
		item = new_map();
		put_s(item, "code", locale->code);
		put_s(item, "name", locale->name);
		put_b(item, "selected", !strcmp(locale->code, state->prefs.language));
		append(items, item);
	}
	set_field(map, "items", items);
}

static void get_zones(ipcbus_value *map)
{
	ipcbus_value *items = new_array();
	char label[SETTINGS_DATETIME_ZONE_TEXT_MAX];
	int32_t current = 0;
	bool known = settings_datetime_current_zone(&current) == 0;

	for (size_t i = 0; i < settings_datetime_zone_count(); i++) {
		int32_t minutes = settings_datetime_zone_at(i);
		ipcbus_value *item = new_map();

		settings_datetime_zone_label(minutes, label, sizeof(label));
		put_i(item, "minutes", minutes);
		put_s(item, "label", label);
		put_b(item, "selected", known && minutes == current);
		append(items, item);
	}
	set_field(map, "items", items);
}

static void get_timeouts(ipcbus_value *map)
{
	ipcbus_value *items = new_array();

	for (size_t i = 0; i < settings_preferences_idle_lock_option_count(); i++) {
		const settings_idle_lock_option *option = settings_preferences_idle_lock_option_at(i);
		ipcbus_value *item = new_map();

		put_i(item, "seconds", option->seconds);
		put_s(item, "label", option->label);
		append(items, item);
	}
	set_field(map, "items", items);
}

/*
 * The information model writes plain rows: "Name: value" lines, and indented
 * lines that continue the row above, as the C pages parse them.
 */
static void get_information(struct settings_state *state, ipcbus_value *map,
	settings_menu_action show, const char *title)
{
	ipcbus_value *items = new_array(), *item = NULL;
	char headline[96], supporting[256];

	show(&state->information);
	supporting[0] = 0;
	headline[0] = 0;
	for (size_t i = 0; i < state->menu.count; i++) {
		const settings_menu_row *row = &state->menu.rows[i];
		const char *text = row->text ? row->text : "";
		const char *split;

		if (row->action || !strcmp(text, title))
			continue;
		if (text[0] == ' ' && item) {
			size_t used = strlen(supporting);

			while (*text == ' ')
				text++;
			snprintf(supporting + used, sizeof(supporting) - used, "%s%s",
				used ? "\n" : "", text);
			continue;
		}
		if (item) {
			put_s(item, "detail", supporting);
			append(items, item);
		}
		split = strstr(text, ": ");
		if (split && (size_t)(split - text) < sizeof(headline)) {
			memcpy(headline, text, (size_t)(split - text));
			headline[split - text] = 0;
			snprintf(supporting, sizeof(supporting), "%s", split + 2);
		} else {
			snprintf(headline, sizeof(headline), "%s", text);
			supporting[0] = 0;
		}
		item = new_map();
		put_s(item, "label", headline);
	}
	if (item) {
		put_s(item, "detail", supporting);
		append(items, item);
	}
	set_field(map, "items", items);
}

static void get_about(struct settings_state *state, ipcbus_value *map)
{
	const settings_system_info *info;

	(void)settings_model_refresh(&state->information.model, SETTINGS_PAGE_SYSTEM);
	info = &state->information.model.system;
	put_s(map, "sysname", info->sysname);
	put_s(map, "release", info->release);
	put_s(map, "machine", info->machine);
	put_s(map, "nodename", info->nodename);
	put_s(map, "cpu_name", info->cpu_name);
}

/* What a choice sends back: it names one network, however the list moves. */
static void wifi_key(const settings_wifi_ap *ap, char *out, size_t size)
{
	int used = snprintf(out, size, "%02x%02x%02x%02x%02x%02x|%s|", ap->bssid[0], ap->bssid[1],
		ap->bssid[2], ap->bssid[3], ap->bssid[4], ap->bssid[5], ap->security);

	for (size_t i = 0; i < ap->ssid_length && used > 0 && (size_t)used + 3U <= size; i++)
		used += snprintf(out + used, size - (size_t)used, "%02x",
			(unsigned char)ap->ssid[i]);
}

#define WIFI_KEY_MAX 112U

static void get_wifi(ipcbus_value *map)
{
	const settings_wifi *wifi;
	ipcbus_value *items = new_array();
	char key[WIFI_KEY_MAX], reason[128] = "";

	settings_services_refresh_wifi();
	wifi = &settings_services_state()->wifi;
	for (size_t i = 0; i < wifi->count; i++) {
		const settings_wifi_ap *ap = &wifi->aps[i];
		ipcbus_value *item = new_map();

		wifi_key(ap, key, sizeof(key));
		put_s(item, "key", key);
		put_s(item, "ssid", ap->ssid);
		put_s(item, "security", ap->security);
		put_i(item, "frequency", ap->frequency);
		put_i(item, "signal_mbm", ap->signal_mbm);
		put_b(item, "open", ap->open);
		append(items, item);
	}
	if (wifi->valid && wifi->error) {
		int error = wifi->error > 0 && wifi->error < 4096 ? (int)wifi->error : EIO;

		snprintf(reason, sizeof(reason), "%s", strerror(error));
	}
	put_b(map, "present", wifi->present);
	put_b(map, "valid", wifi->valid);
	put_b(map, "results_valid", wifi->results_valid);
	put_b(map, "scanning", wifi->scanning);
	put_b(map, "claimed", wifi->claimed);
	put_b(map, "authorized", wifi->authorized);
	put_s(map, "error", reason);
	put_s(map, "interface", wifi->interface);
	put_s(map, "state", wifi->state);
	put_s(map, "authentication", wifi->authentication);
	put_s(map, "ssid", wifi->ssid);
	set_field(map, "items", items);
}

static void get_dvfs(ipcbus_value *map)
{
	const settings_services *services;
	ipcbus_value *items = new_array();

	settings_services_refresh_dvfs();
	services = settings_services_state();
	for (size_t i = 0; i < services->dvfs_count; i++) {
		const settings_dvfs_policy *policy = &services->dvfs[i];
		ipcbus_value *item = new_map(), *choices = new_array();
		char name[24];

		put_s(item, "device", policy->device);
		put_b(item, "devfreq", policy->devfreq);
		put_s(item, "governor", policy->governor);
		put_i(item, "current", policy->current);
		put_i(item, "min", policy->min);
		put_i(item, "max", policy->max);
		for (size_t k = 0; k < 8U; k++)
			if (settings_services_governor_at(policy, k, name, sizeof(name)))
				append(choices, string_value(name));
		set_field(item, "choices", choices);
		append(items, item);
	}
	set_field(map, "items", items);
}

static void get_log(ipcbus_value *map)
{
	const settings_services *services;

	settings_services_refresh_log();
	services = settings_services_state();
	put_b(map, "present", services->log_present);
	put_i(map, "level", services->level);
	put_i(map, "console_level", services->console_level);
	put_i(map, "size", services->log_size);
	put_i(map, "capacity", services->log_capacity);
}

static void get_boot(ipcbus_value *map)
{
	const settings_services *services;
	ipcbus_value *items = new_array();
	char generation[24];

	settings_services_refresh_boot();
	services = settings_services_state();
	for (size_t i = 0; i < services->boot_count; i++) {
		const settings_boot_entry *entry = &services->boot[i];
		ipcbus_value *item = new_map();

		put_s(item, "label", entry->title[0] ? entry->title : entry->id);
		put_s(item, "detail", entry->detail[0] ? entry->detail : entry->version);
		put_b(item, "bad", entry->bad);
		append(items, item);
	}
	snprintf(generation, sizeof(generation), "%llu",
		(unsigned long long)services->boot_generation);
	put_b(map, "present", services->boot_present);
	put_s(map, "generation", generation);
	set_field(map, "items", items);
}

static void get_firmware(ipcbus_value *map)
{
	const settings_smbios *info;
	char text[32];

	settings_services_refresh_smbios();
	info = &settings_services_state()->smbios;
	put_b(map, "present", info->present);
	put_s(map, "source", info->source);
	text[0] = 0;
	if (info->release_valid)
		snprintf(text, sizeof(text), "%u.%u", info->release_major, info->release_minor);
	put_s(map, "release", text);
	put_i(map, "table_size", (int64_t)info->table_size);
	put_s(map, "bios_vendor", info->bios_vendor);
	put_s(map, "bios_version", info->bios_version);
	put_s(map, "system_vendor", info->system_vendor);
	put_s(map, "product", info->product);
	put_s(map, "version", info->version);
	put_s(map, "serial", info->serial);
	put_s(map, "board_vendor", info->board_vendor);
	put_s(map, "board_name", info->board_name);
}

static void get_security(struct settings_state *state, ipcbus_value *map)
{
	const settings_services *services;
	const char *status;

	reload_prefs(state);
	settings_services_refresh_secrets();
	services = settings_services_state();
	if (!services->secret_present)
		status = _("Unavailable");
	else if (services->secret_error == ENOKEY)
		status = _("Locked");
	else if (services->secret_error == ENOENT)
		status = _("No key");
	else if (services->secret_error)
		status = strerror(services->secret_error);
	else
		status = _("Ready");
	put_b(map, "lock_enabled", state->prefs.lock_enabled);
	put_b(map, "pin_configured", state->prefs.lock_pin_hash[0] != 0);
	put_s(map, "secret", status);
	put_b(map, "migrating", services->secret_migrating);
}

static void get_storage(ipcbus_value *map)
{
	const settings_services *services;
	char blocks[24];

	settings_services_refresh_blocks();
	services = settings_services_state();
	snprintf(blocks, sizeof(blocks), "%lld", (long long)services->blocks);
	put_b(map, "present", services->blocks_present);
	put_s(map, "blocks", blocks);
}

static void get_notifications(ipcbus_value *map)
{
	const settings_services *services;
	ipcbus_value *items = new_array();
	const char *reason = "";

	settings_services_refresh_notifications();
	services = settings_services_state();
	if (!services->notifications_present && services->notification_error &&
	    services->notification_error != ENOENT && services->notification_error != ENOTSUP)
		reason = strerror(services->notification_error);
	for (size_t i = 0; i < services->notifications.count; i++) {
		const notification_channel *channel = &services->notifications.channels[i];
		ipcbus_value *item = new_map();

		put_s(item, "app", channel->app);
		put_s(item, "category", channel->category);
		put_i(item, "importance", channel->importance);
		put_b(item, "bypass", channel->bypass_dnd);
		append(items, item);
	}
	put_b(map, "present", services->notifications_present);
	put_s(map, "reason", reason);
	put_b(map, "dnd", services->notifications.dnd);
	put_b(map, "critical", services->notifications.dnd_allow_critical);
	set_field(map, "items", items);
}

static void get_vibration(struct settings_state *state, ipcbus_value *map)
{
	int error = settings_vibration_error();
	bool available = settings_vibration_available();
	bool failed = settings_vibration_probe_error() || settings_vibration_open_error() ||
		settings_vibration_operation_error();
	const char *kind;
	char reason[SETTINGS_DETAIL_MAX] = "";

	(void)state;
	settings_error_text(reason, sizeof(reason), error);
	if (!settings_foreground)
		kind = "background";
	else if (settings_vibration_scanning())
		kind = "checking";
	else if (settings_vibration_active())
		kind = "ready";
	else if (available && !error)
		kind = "retry";
	else
		kind = "unavailable";
	put_s(map, "kind", kind);
	put_s(map, "device", settings_vibration_device_name());
	put_i(map, "intensity", settings_vibration_intensity());
	put_s(map, "reason", !available && (!failed || !error) ? "" : reason);
	put_b(map, "can_retry", available || failed || (error && error != ENODEV));
}

static bool usb_flag(ipcbus_view map, const char *key)
{
	bool value = false;

	(void)ipcbus_view_bool(ipcbus_view_get(map, key), &value);
	return value;
}

/* Where a name is among the chosen functions; their count when it is not. */
static size_t usb_chosen_at(const struct settings_state *state, const char *name)
{
	size_t at = 0;

	while (at < state->function_count && strcmp(state->functions[at], name))
		at++;
	return at;
}

static void usb_choose(struct settings_state *state, const char *name)
{
	if (state->function_count < USB_FUNCTION_MAX && strlen(name) < USB_NAME_MAX)
		strlcpy(state->functions[state->function_count++], name, USB_NAME_MAX);
}

/* Until the user edits, the chosen functions are the ones in use. */
static void usb_follow(struct settings_state *state, ipcbus_view functions)
{
	if (state->editing_functions)
		return;
	state->function_count = 0;
	for (size_t i = 0; i < ipcbus_view_count(functions) && i < USB_FUNCTION_MAX; i++) {
		const char *name = ipcbus_view_key_at(functions, i, NULL);
		const char *value = ipcbus_view_string(ipcbus_view_at(functions, i), NULL);

		if (name && value && strcmp(value, "disabled"))
			usb_choose(state, name);
	}
}

static void get_usb(struct settings_state *state, ipcbus_value *map)
{
	settings_gadget *gadget = &state->usb;
	ipcbus_value *functions_out = new_array(), *luns_out = new_array();
	ipcbus_view link, change, functions, luns;
	const char *composition, *speed;
	int64_t error = 0;
	bool busy, managed;

	(void)settings_gadget_refresh(gadget);
	watch(state, &state->usb_watch, gadget->bus, "settings.usb");
	link = settings_gadget_property(gadget, GADGET_LINK);
	change = settings_gadget_property(gadget, GADGET_SWITCH);
	functions = ipcbus_view_get(link, "functions");
	luns = settings_gadget_property(gadget, GADGET_LUNS);
	composition = ipcbus_view_string(settings_gadget_property(gadget, GADGET_COMPOSITION), NULL);
	speed = ipcbus_view_string(ipcbus_view_get(link, "speed"), NULL);
	busy = usb_flag(change, "testing") || usb_flag(change, "pending");
	managed = ipcbus_view_type(luns) == IPCBUS_TYPE_ARRAY;
	put_s(map, "composition", composition ? composition : "");
	put_s(map, "speed", speed && strcmp(speed, "unknown") ? speed : "");
	put_s(map, "error", ipcbus_view_int(ipcbus_view_get(change, "error"), &error) && error ?
		strerror((int)error) : "");
	put_b(map, "busy", busy);
	put_b(map, "can_confirm", settings_gadget_can_confirm(gadget));
	put_b(map, "managed", managed);
	usb_follow(state, functions);
	for (size_t i = 0; i < ipcbus_view_count(functions) && i < USB_FUNCTION_MAX; i++) {
		const char *name = ipcbus_view_key_at(functions, i, NULL);
		const char *value = ipcbus_view_string(ipcbus_view_at(functions, i), NULL);
		ipcbus_value *item;

		if (!value || !name)
			continue;
		item = new_map();
		put_s(item, "name", name);
		put_s(item, "state", value);
		put_b(item, "selected", usb_chosen_at(state, name) < state->function_count);
		append(functions_out, item);
	}
	for (size_t i = 0; managed && i < ipcbus_view_count(luns); i++) {
		ipcbus_view lun = ipcbus_view_at(luns, i);
		const char *path;
		ipcbus_value *item;
		int64_t id;

		if (!ipcbus_view_int(ipcbus_view_get(lun, "lun"), &id) || id < 0 || id >= 16)
			continue;
		path = ipcbus_view_string(ipcbus_view_get(lun, "path"), NULL);
		item = new_map();
		put_i(item, "lun", id);
		put_b(item, "read_only", usb_flag(lun, "read_only"));
		put_b(item, "removable", usb_flag(lun, "removable"));
		put_b(item, "ejected", usb_flag(lun, "ejected"));
		put_s(item, "path", path ? path : "");
		append(luns_out, item);
	}
	set_field(map, "functions", functions_out);
	put_b(map, "editing", state->editing_functions);
	set_field(map, "luns", luns_out);
	put_b(map, "read_only", state->read_only);
	put_b(map, "removable", state->removable);
	put_s(map, "image", state->image_path);
	put_b(map, "has_image", state->image_fd >= 0);
	if (state->view == VIEW_USB)
		set_confirming(state, busy ? settings_gadget_can_confirm(gadget) :
			managed && state->editing_functions);
}

/*
 * A source that could not be watched would leave its page silently out of date:
 * say so, and try again each time the page is read.
 */
static void watch_again(struct settings_state *state, const char *section)
{
	static const char *const bus_sections[] = {
		"wifi", "dvfs", "log", "boot", "firmware", "security", "storage", "notifications",
	};
	uint64_t *id = NULL;
	const char *callback = NULL;
	int fd = -1;

	if (!strcmp(section, "usb")) {
		id = &state->usb_watch;
		callback = "settings.usb";
		fd = state->usb.bus;
	} else if (!strcmp(section, "bluetooth")) {
		id = &state->bluetooth_watch;
		callback = "settings.bluetooth";
		fd = state->bluetooth.bus;
	}
	for (size_t i = 0; !id && i < sizeof(bus_sections) / sizeof(*bus_sections); i++)
		if (!strcmp(section, bus_sections[i])) {
			id = &state->bus_watch;
			callback = "settings.bus";
			fd = settings_services_state()->bus;
		}
	if (!id || fd < 0)
		return;
	watch(state, id, fd, callback);
	if (!*id && !state->status[0])
		snprintf(state->status, sizeof(state->status), "%s",
			_("Live updates are unavailable; reopen the page to refresh."));
}

/* Whether a device waits for the user's answer; a code only shown needs none. */
static bool pairing_asks(const ipcbus_value *bluetooth)
{
	const ipcbus_value *devices = ipcbus_value_get(bluetooth, "Devices");

	for (size_t i = 0; i < ipcbus_value_count(devices); i++) {
		const char *prompt = ipcbus_value_as_string(
			ipcbus_value_get(ipcbus_value_at(devices, i), "Prompt"), NULL);

		if (prompt && prompt[0] && strcmp(prompt, "PasskeyNotify"))
			return true;
	}
	return false;
}

/* settings.get(section): one page's data, read when the page draws. */
static int api_get(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *section = ipcbus_value_as_string(args[0].value, NULL);
	ipcbus_value *map;

	(void)count;
	if (!state || !section)
		return errno = EINVAL, -1;
	(void)output_sync(state);
	build_failed = false;
	map = new_map();
	if (!strcmp(section, "prefs"))
		get_prefs(state, map);
	else if (!strcmp(section, "timeouts"))
		get_timeouts(map);
	else if (!strcmp(section, "themes"))
		get_themes(state, map);
	else if (!strcmp(section, "locales"))
		get_locales(state, map);
	else if (!strcmp(section, "clock"))
		put_clock(map);
	else if (!strcmp(section, "zones"))
		get_zones(map);
	else if (!strcmp(section, "input"))
		get_information(state, map, settings_live_information_show_input,
			_("Input devices"));
	else if (!strcmp(section, "network"))
		get_information(state, map, settings_live_information_show_network, _("Network"));
	else if (!strcmp(section, "system"))
		get_information(state, map, settings_live_information_show_system, _("System"));
	else if (!strcmp(section, "about"))
		get_about(state, map);
	else if (!strcmp(section, "wifi"))
		get_wifi(map);
	else if (!strcmp(section, "wifi_ap")) {
		put_s(map, "ssid", state->selected_ap.ssid);
		put_s(map, "security", state->selected_ap.security);
		put_b(map, "open", state->selected_ap.open);
	} else if (!strcmp(section, "dvfs"))
		get_dvfs(map);
	else if (!strcmp(section, "log"))
		get_log(map);
	else if (!strcmp(section, "boot"))
		get_boot(map);
	else if (!strcmp(section, "firmware"))
		get_firmware(map);
	else if (!strcmp(section, "security"))
		get_security(state, map);
	else if (!strcmp(section, "storage"))
		get_storage(map);
	else if (!strcmp(section, "notifications"))
		get_notifications(map);
	else if (!strcmp(section, "vibration"))
		get_vibration(state, map);
	else if (!strcmp(section, "bluetooth")) {
		int rc = settings_bluetooth_refresh(&state->bluetooth);

		pairing_report(state);
		put_b(map, "available", rc >= 0);
		if (rc >= 0 && state->bluetooth.state)
			set_field(map, "state", script_tree_clone(state->bluetooth.state));
		if (state->view == VIEW_BLUETOOTH)
			set_confirming(state, rc >= 0 && pairing_asks(state->bluetooth.state));
	} else if (!strcmp(section, "usb"))
		get_usb(state, map);
	else {
		ipcbus_value_free(map);
		return errno = EINVAL, -1;
	}
	watch_again(state, section);
	put_s(map, "status", state->status);
	if (build_failed || !map) {
		ipcbus_value_free(map);
		return errno = ENOMEM, -1;
	}
	result->value = map;
	return 0;
}

static const char *argument_string(const ipcbus_value *args, const char *key)
{
	return ipcbus_value_as_string(ipcbus_value_get(args, key), NULL);
}

static bool argument_int(const ipcbus_value *args, const char *key, int64_t *out)
{
	return ipcbus_value_as_int(ipcbus_value_get(args, key), out);
}

static void usb_chosen(void *opaque, int error, const gui_file_chooser_result *chosen)
{
	struct settings_state *state = opaque;

	state->chooser = NULL;
	if (error == ECANCELED)
		return;
	if (!error && chosen && chosen->count == 1) {
		const gui_file_chooser_file *file = &chosen->files[0];
		int fd = settings_gadget_open(file->path, file->fd, !state->chooser_writable);

		if (fd < 0)
			error = errno;
		else {
			state->read_only = !state->chooser_writable;
			if (state->image_fd >= 0)
				close(state->image_fd);
			state->image_fd = fd;
			strlcpy(state->image_path, file->path, sizeof(state->image_path));
			close(file->fd);
			state->status[0] = 0;
			emit(state, "usb");
			return;
		}
	}
	if (chosen)
		for (size_t i = 0; i < chosen->count; i++)
			close(chosen->files[i].fd);
	status_error(state, _("Choose image"), error ? error : EPROTO);
	emit(state, "usb");
}

/* Only an image to be written is asked for with write access. */
static int usb_ask(struct settings_state *state, bool writable)
{
	struct gui_file_chooser_options options = {.mode = GUI_FILE_CHOOSER_OPEN,
		.writable = writable,
		.title = writable ? _("Choose writable disk image") : _("Choose disk image")};

	state->chooser_writable = writable;
	state->chooser = gui_file_chooser_request(state->usb.bus, &options, usb_chosen, state);
	return state->chooser ? 0 : -1;
}

static void usb_done(struct settings_state *state, const char *operation, int result)
{
	if (result < 0)
		status_error(state, operation, errno);
	else
		state->status[0] = 0;
}

/* The functions as usbd has them now. */
static ipcbus_view usb_functions(struct settings_state *state)
{
	(void)settings_gadget_refresh(&state->usb);
	return ipcbus_view_get(settings_gadget_property(&state->usb, GADGET_LINK), "functions");
}

static bool usb_listed(ipcbus_view functions, const char *name)
{
	for (size_t i = 0; i < ipcbus_view_count(functions) && i < USB_FUNCTION_MAX; i++) {
		const char *listed = ipcbus_view_key_at(functions, i, NULL);

		if (listed && !strcmp(listed, name))
			return true;
	}
	return false;
}

static int usb_toggle(struct settings_state *state, const char *name)
{
	ipcbus_view functions = usb_functions(state);
	size_t at;

	if (!name || !usb_listed(functions, name))
		return errno = ENOENT, -1;
	usb_follow(state, functions);
	at = usb_chosen_at(state, name);
	if (at < state->function_count)
		memmove(state->functions[at], state->functions[at + 1U],
			(--state->function_count - at) * USB_NAME_MAX);
	else
		usb_choose(state, name);
	state->editing_functions = true;
	return 0;
}

static int usb_test(struct settings_state *state)
{
	char names[256] = "";
	ipcbus_view functions = usb_functions(state);
	size_t found = 0;

	usb_follow(state, functions);
	/* The composition is in the service's order, of the chosen names it still has. */
	for (size_t i = 0; i < ipcbus_view_count(functions) && i < USB_FUNCTION_MAX; i++) {
		const char *name = ipcbus_view_key_at(functions, i, NULL);

		if (!name || usb_chosen_at(state, name) >= state->function_count)
			continue;
		found++;
		if ((names[0] && strlcat(names, ",", sizeof(names)) >= sizeof(names)) ||
		    strlcat(names, name, sizeof(names)) >= sizeof(names))
			return errno = EOVERFLOW, -1;
	}
	if (found != state->function_count)
		return errno = ENOENT, -1;
	if (settings_gadget_test(&state->usb, names[0] ? names : "none") < 0)
		return -1;
	state->editing_functions = false;
	return 0;
}

/* A LUN number is reused: it is acted on only while it still holds the file shown. */
static int usb_lun(struct settings_state *state, bool eject, int64_t lun, const char *path)
{
	ipcbus_view luns;

	(void)settings_gadget_refresh(&state->usb);
	luns = settings_gadget_property(&state->usb, GADGET_LUNS);
	for (size_t i = 0; path && lun >= 0 && i < ipcbus_view_count(luns); i++) {
		ipcbus_view entry = ipcbus_view_at(luns, i);
		const char *held = ipcbus_view_string(ipcbus_view_get(entry, "path"), NULL);
		int64_t id;

		if (ipcbus_view_int(ipcbus_view_get(entry, "lun"), &id) && id == lun &&
		    !strcmp(held ? held : "", path))
			return settings_gadget_lun(&state->usb, eject, (unsigned)lun);
	}
	return errno = ENOENT, -1;
}

static void do_usb(struct settings_state *state, const char *action,
	const ipcbus_value *args)
{
	int64_t value = 0;
	bool number = argument_int(args, "value", &value);

	if (!strcmp(action, "usb.toggle")) {
		usb_done(state, _("USB functions"), usb_toggle(state, argument_string(args, "name")));
	} else if (!strcmp(action, "usb.test")) {
		usb_done(state, _("Test composition"), usb_test(state));
	} else if (!strcmp(action, "usb.confirm")) {
		usb_done(state, _("Keep composition"), settings_gadget_confirm(&state->usb));
	} else if (!strcmp(action, "usb.eject") || !strcmp(action, "usb.remove")) {
		bool eject = !strcmp(action, "usb.eject");

		usb_done(state, eject ? _("Eject") : _("Remove"),
			usb_lun(state, eject, number ? value : -1, argument_string(args, "name")));
	} else if (state->chooser) {
		return;
	} else if (!strcmp(action, "usb.read_only") || !strcmp(action, "usb.removable")) {
		bool *option = !strcmp(action, "usb.read_only") ? &state->read_only :
			&state->removable;

		/* The chosen image is opened again for the new mode, or nothing changes. */
		if (option == &state->read_only && state->image_fd >= 0) {
			int fd = settings_gadget_open(state->image_path, state->image_fd, !*option);

			if (fd < 0) {
				status_error(state, _("Set image mode"), errno);
				/* A file known by name alone cannot be reopened: ask for a writable one. */
				if (*option && state->image_path[0] != '/')
					(void)usb_ask(state, true);
				return;
			}
			close(state->image_fd);
			state->image_fd = fd;
		}
		*option = !*option;
		state->status[0] = 0;
	} else if (!strcmp(action, "usb.choose")) {
		if (usb_ask(state, !state->read_only) < 0)
			usb_done(state, _("Choose image"), -1);
	} else if (!strcmp(action, "usb.add")) {
		int result = settings_gadget_add(&state->usb, state->image_fd, state->read_only,
			state->removable);

		if (!result) {
			close(state->image_fd);
			state->image_fd = -1;
			state->image_path[0] = 0;
		}
		usb_done(state, _("Add image"), result);
	}
}

static void choose_wallpaper(struct settings_state *state, const char *name)
{
	shell_prefs_wallpaper wallpaper;
	gui_wallpaper_state current, updated;
	bool changed;
	int bus;

	if (!name || shell_prefs_parse_wallpaper(name, &wallpaper))
		return;
	if ((bus = gui_bus()) < 0 || gui_wallpaper_read(bus, &current) < 0 ||
	    gui_wallpaper_set_preset(bus, current.id, wallpaper, &updated, &changed) < 0) {
		status_error(state, _("Wallpaper"), errno);
		return;
	}
	state->prefs.wallpaper = updated.preset;
	state->status[0] = 0;
}

static void choose_theme(struct settings_state *state, const char *id)
{
	shell_prefs previous = state->prefs;
	size_t count = 0;

	if (!id || aux_theme_pack_list(packs, AUX_THEME_PACK_MAX, &count) < 0)
		return;
	for (size_t i = 0; i < count; i++) {
		if (strcmp(packs[i].id, id))
			continue;
		snprintf(state->prefs.theme_pack, sizeof(state->prefs.theme_pack), "%s",
			packs[i].id);
		state->prefs.theme = packs[i].appearance;
		(void)commit(state, &previous);
		return;
	}
}

static void choose_language(struct settings_state *state, const char *code)
{
	shell_prefs previous = state->prefs;

	if (!code || strlen(code) >= sizeof(state->prefs.language))
		return;
	strlcpy(state->prefs.language, code, sizeof(state->prefs.language));
	(void)gui_i18n_set_locale(code);
	if (commit(state, &previous) < 0)
		(void)gui_i18n_set_locale(state->prefs.language);
}

static void do_preference(struct settings_state *state, const char *action,
	const ipcbus_value *args)
{
	const char *name = argument_string(args, "name");
	shell_prefs previous = state->prefs;
	int64_t value = 0;
	bool number = argument_int(args, "value", &value);

	if (!strcmp(action, "mode")) {
		shell_prefs_mode mode;

		if (!name || shell_prefs_parse_mode(name, &mode))
			return;
		state->prefs.mode = mode;
	} else if (!strcmp(action, "nav")) {
		shell_prefs_nav nav;

		if (!name || shell_prefs_parse_nav(name, &nav))
			return;
		state->prefs.nav = nav;
	} else if (!strcmp(action, "sensitivity")) {
		if (!number || value < 0 || value > 2)
			return;
		state->prefs.gesture_sensitivity = (uint32_t)value;
	} else if (!strcmp(action, "edge")) {
		uint32_t width = previous.gesture_edge_width_dp;

		if (value > 0)
			width = width <= SHELL_PREFS_GESTURE_EDGE_MAX - 4U ?
				width + 4U : SHELL_PREFS_GESTURE_EDGE_MAX;
		else
			width = width >= SHELL_PREFS_GESTURE_EDGE_MIN + 4U ?
				width - 4U : SHELL_PREFS_GESTURE_EDGE_MIN;
		state->prefs.gesture_edge_width_dp = width;
	} else if (!strcmp(action, "gesture_handle")) {
		state->prefs.gesture_handle_visible = value != 0;
	} else if (!strcmp(action, "gesture_immersive")) {
		state->prefs.gesture_immersive = value != 0;
	} else if (!strcmp(action, "show_fps")) {
		state->prefs.show_fps = value != 0;
	} else if (!strcmp(action, "lock_enabled")) {
		state->prefs.lock_enabled = value != 0;
	} else if (!strcmp(action, "idle_lock")) {
		if (!number || value < 0 || value > UINT32_MAX ||
		    !settings_preferences_idle_lock_option_for_seconds((uint32_t)value)) {
			status_error(state, "Lock timeout", EINVAL);
			return;
		}
		state->prefs.idle_lock_sec = (uint32_t)value;
	} else if (!strcmp(action, "dpi")) {
		/* The step starts from the output's own density, which has to be known. */
		if (output_sync(state) < 0) {
			status_error(state, "DPI", errno);
			return;
		}
		state->prefs.dpi = settings_preferences_step_dpi(
			shell_prefs_resolve_dpi(previous.dpi, state->output_dpi), value > 0);
	} else if (!strcmp(action, "brightness")) {
		bool failed = false;
		int error = 0;

		state->prefs.brightness = settings_preferences_step_brightness(
			previous.brightness, value > 0);
		if (state->prefs.brightness == previous.brightness)
			return;
		if ((output_sync(state) < 0 ||
		     settings_backlight_apply_output(state->output, state->prefs.brightness) < 0) &&
		    settings_backlight_apply(NULL, state->prefs.brightness) < 0) {
			failed = true;
			error = errno;
		}
		(void)commit(state, &previous);
		if (failed && !state->status[0])
			status_error(state, "Backlight", error);
		return;
	} else if (!strcmp(action, "pointer_speed")) {
		state->prefs.pointer_speed = settings_preferences_step_pointer_speed(
			previous.pointer_speed, value > 0);
	} else if (!strcmp(action, "clear_cutout")) {
		state->prefs.cutout_x = 0;
		state->prefs.cutout_y = 0;
		state->prefs.cutout_w = 0;
		state->prefs.cutout_h = 0;
	} else {
		return;
	}
	(void)commit(state, &previous);
}

/*
 * The passphrase goes from its textarea to the service and no further. One of the
 * wrong form is kept so that it can be corrected; leaving, hiding or closing the
 * page scrubs it, as does every other outcome here.
 */
static void wifi_connect(struct settings_state *state, const char **next)
{
	const settings_wifi *wifi = &settings_services_state()->wifi;
	const settings_wifi_ap *ap = &state->selected_ap;
	lv_obj_t *input = field_input(state, "password");
	const char *password = input ? lv_textarea_get_text(input) : NULL;
	bool listed = false;

	if (state->view != VIEW_WIFI_PASSWORD || !password) {
		status_error(state, _("Connect"), ENODEV);
		wipe_field(state, "password");
		return;
	}
	if (!settings_services_wifi_password_valid(ap->security, password, strlen(password))) {
		snprintf(state->status, sizeof(state->status), "%s",
			!strcmp(ap->security, "sae") ?
			_("Passphrase must be 1 to 255 UTF-8 bytes.") :
			_("Passphrase must be 8 to 63 UTF-8 bytes or 64 hex digits."));
		return;
	}
	/* The passphrase goes to the network chosen, and only while it is still that one. */
	settings_services_refresh_wifi();
	for (size_t i = 0; i < wifi->count; i++)
		if (wifi->aps[i].ssid_length == ap->ssid_length &&
		    !memcmp(wifi->aps[i].ssid, ap->ssid, ap->ssid_length) &&
		    !memcmp(wifi->aps[i].bssid, ap->bssid, sizeof(ap->bssid)) &&
		    !strcmp(wifi->aps[i].security, ap->security))
			listed = true;
	if (!listed)
		status_error(state, _("Connect"), ENOENT);
	else if (settings_services_wifi_connect_ap(ap, password) < 0)
		status_error(state, _("Connect"), errno);
	else
		*next = "connected";
	wipe_field(state, "password");
}

/*
 * Answers a passkey request with the digits typed, which the script never sees.
 * They are kept and scrubbed as the passphrase is.
 */
static void bluetooth_passkey(struct settings_state *state, const ipcbus_value *args)
{
	const char *adapter = argument_string(args, "adapter");
	lv_obj_t *input = field_input(state, "passkey");
	const char *text = input ? lv_textarea_get_text(input) : NULL;
	int64_t handle = 0, connection = 0;
	ipcbus_value *reply;
	uint32_t passkey = 0;
	size_t digits = 0;

	if (state->view != VIEW_BLUETOOTH || !adapter || !text ||
	    !argument_int(args, "handle", &handle) ||
	    !argument_int(args, "connection", &connection)) {
		status_error(state, _("Confirm pairing"), ENODEV);
		wipe_field(state, "passkey");
		return;
	}
	for (; digits < 6U && text[digits] >= '0' && text[digits] <= '9'; digits++)
		passkey = passkey * 10U + (uint32_t)(text[digits] - '0');
	if (digits != 6U || text[digits]) {
		snprintf(state->status, sizeof(state->status), "%s", _("Enter six digits"));
		return;
	}
	build_failed = false;
	reply = new_map();
	put_i(reply, "Handle", handle);
	put_i(reply, "Connection", connection);
	put_b(reply, "Accept", true);
	put_i(reply, "Passkey", passkey);
	explicit_bzero(&passkey, sizeof(passkey));
	if (build_failed || !reply)
		status_error(state, _("Confirm pairing"), ENOMEM);
	else if (settings_bluetooth_call(&state->bluetooth, adapter, "UserConfirmReply", reply) < 0)
		status_error(state, _("Confirm pairing"), errno);
	else
		state->status[0] = 0;
	ipcbus_value_free(reply);
	wipe_field(state, "passkey");
}

/* The devices of a Bluetooth state that wait for an answer to their pairing. */
static size_t pairing_list(const ipcbus_value *bluetooth, struct pairing *list)
{
	const ipcbus_value *devices = ipcbus_value_get(bluetooth, "Devices");
	size_t count = 0;

	for (size_t i = 0; i < ipcbus_value_count(devices) && count < PAIRING_MAX; i++) {
		const ipcbus_value *device = ipcbus_value_at(devices, i);
		const char *adapter = argument_string(device, "Adapter");
		const char *prompt = argument_string(device, "Prompt");
		struct pairing *pairing = &list[count];

		if (!adapter || !prompt || !prompt[0] ||
		    !argument_int(device, "Handle", &pairing->handle) ||
		    !argument_int(device, "Connection", &pairing->connection) ||
		    strlcpy(pairing->adapter, adapter, sizeof(pairing->adapter)) >=
		    sizeof(pairing->adapter))
			continue;
		/* A code only shown here is typed on the device: the link has to go. */
		pairing->notify = !strcmp(prompt, "PasskeyNotify");
		count++;
	}
	return count;
}

/* Refuses one pairing, or drops its link; 0 or an errno. Runs off the UI thread. */
static int pairing_end(settings_bluetooth *bluetooth, const struct pairing *pairing,
	bool disconnect)
{
	ipcbus_value *arguments = ipcbus_value_map();
	ipcbus_value *handle = ipcbus_value_int(pairing->handle);
	ipcbus_value *connection = ipcbus_value_int(pairing->connection);
	ipcbus_value *accept = disconnect ? NULL : ipcbus_value_bool(false);
	int error = ENOMEM;

	/* Not put_i() and its kind: their failure flag belongs to the UI thread. */
	if (!arguments || !handle || !connection || (!disconnect && !accept))
		goto out;
	if (ipcbus_value_set(arguments, "Handle", handle) < 0)
		goto out;
	handle = NULL;
	if (ipcbus_value_set(arguments, "Connection", connection) < 0)
		goto out;
	connection = NULL;
	if (accept && ipcbus_value_set(arguments, "Accept", accept) < 0)
		goto out;
	accept = NULL;
	error = settings_bluetooth_call(bluetooth, pairing->adapter,
		disconnect ? "Disconnect" : "UserConfirmReply", arguments) < 0 ? errno : 0;
out:
	ipcbus_value_free(arguments);
	ipcbus_value_free(handle);
	ipcbus_value_free(connection);
	ipcbus_value_free(accept);
	return error;
}

static bool pairing_late(const struct timespec *start)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
		return true;
	return (now.tv_sec - start->tv_sec) * 1000 +
		(now.tv_nsec - start->tv_nsec) / 1000000 >= PAIRING_CANCEL_MS;
}

/*
 * Ends the pairings a hidden or closing window leaves unanswered, over its own
 * connection. A refusal that fails, or a state that cannot be read again, falls
 * back to Disconnect. No call starts once PAIRING_CANCEL_MS has passed.
 */
static int pairing_cancel_work(void *opaque, char **result, size_t *length)
{
	struct pairing_cancel *cancel = opaque;
	settings_bluetooth bluetooth = {.bus = -1};
	struct timespec start = {0};
	bool fresh;
	int error = 0, unread = 0;

	(void)result;
	(void)length;
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	fresh = settings_bluetooth_refresh(&bluetooth) >= 0;
	if (fresh)
		cancel->count = pairing_list(bluetooth.state, cancel->pairings);
	else
		unread = errno ? errno : EIO;
	for (size_t i = 0; i < cancel->count; i++) {
		const struct pairing *pairing = &cancel->pairings[i];
		bool disconnect = !fresh || pairing->notify;
		int failed = pairing_late(&start) ? ETIMEDOUT :
			pairing_end(&bluetooth, pairing, disconnect);

		if (failed && !disconnect && !pairing_late(&start))
			failed = pairing_end(&bluetooth, pairing, true);
		if (failed)
			error = failed;
	}
	/* Without a fresh state, only the links that were known can be called ended. */
	if (!error && !cancel->count)
		error = unread;
	settings_bluetooth_close(&bluetooth);
	if (error) {
		fprintf(stderr, "settings: cancel pairing: %s\n", strerror(error));
		__atomic_store_n(&cancel->state->cancel_error, error, __ATOMIC_RELEASE);
	}
	free(cancel);
	return error;
}

/* Starts ending the open pairings; true when the script will hear of the end. */
static bool bluetooth_reject(struct settings_state *state)
{
	struct pairing_cancel *cancel;
	uint64_t id;
	int error = ENOSYS;

	if (!state->bluetooth.state)
		return false;
	cancel = calloc(1, sizeof(*cancel));
	if (cancel) {
		cancel->state = state;
		cancel->count = pairing_list(state->bluetooth.state, cancel->pairings);
		if (state->host->submit_work &&
		    !state->host->submit_work(state->host->ctx, pairing_cancel_work, cancel,
			    "settings.pairing", &id))
			return true;
		if (state->host->submit_work)
			error = errno;
		free(cancel);
	} else {
		error = ENOMEM;
	}
	fprintf(stderr, "settings: cancel pairing: %s\n", strerror(error));
	__atomic_store_n(&state->cancel_error, error, __ATOMIC_RELEASE);
	return false;
}

/*
 * The window is hidden or closing: the pages that hold a typed secret or an open
 * question are left at once, before the script navigates. True while pairings
 * are still being ended.
 */
static bool hide_secrets(struct settings_state *state)
{
	bool pending = state->view == VIEW_BLUETOOTH && bluetooth_reject(state);

	if (state->view == VIEW_PIN || state->view == VIEW_WIFI_PASSWORD ||
	    state->view == VIEW_BLUETOOTH)
		change_view(state, VIEW_OTHER);
	return pending;
}

static void do_wifi(struct settings_state *state, const char *action,
	const ipcbus_value *args, const char **next)
{
	const settings_wifi *wifi = &settings_services_state()->wifi;

	state->status[0] = 0;
	if (!strcmp(action, "wifi.scan")) {
		if (settings_services_wifi_scan() < 0)
			status_error(state, _("Scan"), errno);
	} else if (!strcmp(action, "wifi.disconnect")) {
		if (settings_services_wifi_disconnect() < 0)
			status_error(state, _("Disconnect"), errno);
	} else if (!strcmp(action, "wifi.select")) {
		const char *wanted = argument_string(args, "name");
		const settings_wifi_ap *ap = NULL;
		char key[WIFI_KEY_MAX];

		for (size_t i = 0; wanted && i < wifi->count; i++) {
			wifi_key(&wifi->aps[i], key, sizeof(key));
			if (!strcmp(key, wanted))
				ap = &wifi->aps[i];
		}
		if (!ap) {
			status_error(state, _("Connect"), ENOENT);
		} else if (!strcmp(ap->security, "unsupported")) {
			snprintf(state->status, sizeof(state->status), "%s",
				_("This network uses a security type that is not supported."));
		} else if (!ap->ssid_length) {
			snprintf(state->status, sizeof(state->status), "%s",
				_("Hidden networks need an SSID and are not supported here."));
		} else if (ap->open) {
			settings_wifi_ap chosen = *ap;

			if (settings_services_wifi_connect_ap(&chosen, NULL) < 0)
				status_error(state, _("Connect"), errno);
		} else {
			state->selected_ap = *ap;
			*next = "password";
		}
	} else if (!strcmp(action, "wifi.connect")) {
		wifi_connect(state, next);
	}
}

static void do_notification(struct settings_state *state, const char *action,
	const ipcbus_value *args)
{
	settings_services *services = settings_services_state();
	int64_t value = 0;
	int result = -1;

	(void)argument_int(args, "value", &value);
	if (!strcmp(action, "dnd")) {
		if (value < 0 || value > 2)
			return;
		if (services->bus >= 0)
			result = notification_client_set_dnd(services->bus, NOTIFICATION_BUS_PATH,
				value != 0, value != 2);
		else
			errno = ENOENT;
		usb_done(state, "Set do not disturb", result);
	} else {
		const char *app = argument_string(args, "app");
		const char *category = argument_string(args, "category");
		const notification_channel *found = NULL;
		notification_channel channel;

		/* The channel is written whole, so start from what the service has now. */
		settings_services_refresh_notifications();
		services = settings_services_state();
		for (size_t i = 0; app && category && i < services->notifications.count; i++)
			if (!strcmp(services->notifications.channels[i].app, app) &&
			    !strcmp(services->notifications.channels[i].category, category))
				found = &services->notifications.channels[i];
		if (!services->notifications_present || !found || value < 0 ||
		    value > (!strcmp(action, "importance") ? NOTIFICATION_IMPORTANCE_HIGH : 1)) {
			errno = EINVAL;
			usb_done(state, "Set notification channel", -1);
			return;
		}
		channel = *found;
		if (!strcmp(action, "importance"))
			channel.importance = (notification_importance)value;
		else
			channel.bypass_dnd = value != 0;
		if (services->bus >= 0)
			result = notification_client_set_channel(services->bus, NOTIFICATION_BUS_PATH,
				&channel);
		else
			errno = ENOENT;
		usb_done(state, "Set notification channel", result);
	}
}

static void do_service(struct settings_state *state, const char *action,
	const ipcbus_value *args)
{
	settings_services *services = settings_services_state();
	const char *name = argument_string(args, "name");
	int64_t value = 0;

	(void)argument_int(args, "value", &value);
	state->status[0] = 0;
	if (!strcmp(action, "governor")) {
		const char *device = argument_string(args, "device");
		int result = -1;

		settings_services_refresh_dvfs();
		services = settings_services_state();
		errno = ENOENT;
		for (size_t i = 0; device && name && i < services->dvfs_count; i++)
			if (!strcmp(services->dvfs[i].device, device) &&
			    services->dvfs[i].devfreq == (value != 0)) {
				result = settings_services_set_governor(i, name);
				break;
			}
		if (result < 0)
			status_error(state, _("Set governor"), errno);
	} else if (!strcmp(action, "log_level") || !strcmp(action, "console_level")) {
		if (settings_services_set_level(!strcmp(action, "console_level"), (int)value) < 0)
			status_error(state, _("Set log level"), errno);
	} else if (!strcmp(action, "rescan")) {
		if (settings_services_rescan_boot() < 0)
			status_error(state, _("Rescan"), errno);
	} else if (!strcmp(action, "zone")) {
		if (settings_datetime_set_zone(SETTINGS_DATETIME_TZ_PATH, (int32_t)value) < 0)
			status_error(state, "Set time zone", errno);
	} else if (!strcmp(action, "shift_time")) {
		if (settings_datetime_shift(value) < 0)
			status_error(state, "Set time", errno);
	} else if (!strcmp(action, "clear_pin")) {
		shell_prefs previous = state->prefs;

		if (shell_prefs_remove_pin() < 0) {
			status_error(state, "Clear PIN", errno);
			return;
		}
		state->prefs.lock_pin_hash[0] = 0;
		(void)commit(state, &previous);
	}
}

static void do_vibration(struct settings_state *state, const char *action,
	const ipcbus_value *args, const char **next)
{
	int64_t value = 0;
	int result;

	(void)argument_int(args, "value", &value);
	if (!strcmp(action, "vibration.tick")) {
		if (state->view != VIEW_VIBRATION || settings_vibration_scanning() ||
		    !settings_vibration_active())
			return;
		result = settings_vibration_tick(settings_vibration_now_ms());
		if (result < 0) {
			int error = errno;

			settings_vibration_suspend();
			settings_error_message(state->status, sizeof(state->status), _("Vibration"),
				error);
		} else if (result > 0) {
			*next = "tick";
		}
		return;
	}
	state->status[0] = 0;
	if (!settings_foreground) {
		settings_vibration_suspend();
		snprintf(state->status, sizeof(state->status), "%s",
			_("Vibration test requires the foreground window."));
	} else if (!strcmp(action, "vibration.retry")) {
		vibration_start(state);
	} else if (!strcmp(action, "vibration.intensity")) {
		if (value < 1 || value > 100 ||
		    settings_vibration_set_intensity((unsigned)value) < 0)
			settings_error_message(state->status, sizeof(state->status),
				_("Set vibration intensity"), errno);
	} else if (!strcmp(action, "vibration.single")) {
		if (settings_vibration_play_single() < 0 && errno != EAGAIN) {
			settings_error_message(state->status, sizeof(state->status), _("Vibration"),
				errno);
			settings_vibration_suspend();
		}
	} else if (!strcmp(action, "vibration.pattern")) {
		result = settings_vibration_play_pattern(settings_vibration_now_ms());
		if (result < 0) {
			settings_error_message(state->status, sizeof(state->status), _("Vibration"),
				errno);
			settings_vibration_suspend();
		} else if (result > 0) {
			*next = "tick";
		}
	}
}

/* settings.do(action, args): one change; returns what the page does next. */
static int api_do(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *action = ipcbus_value_as_string(args[0].value, NULL);
	const ipcbus_value *options = count > 1 ? args[1].value : NULL;
	const char *next = "";

	if (!state || !action || (options && ipcbus_value_type(options) != IPCBUS_TYPE_MAP &&
	    ipcbus_value_type(options) != IPCBUS_TYPE_NULL))
		return errno = EINVAL, -1;
	(void)output_sync(state);
	if (!strcmp(action, "bluetooth.passkey")) {
		bluetooth_passkey(state, options);
	} else if (!strcmp(action, "bluetooth.clear")) {
		wipe_field(state, "passkey");
	} else if (!strcmp(action, "hide")) {
		if (hide_secrets(state))
			next = "cancel";
	} else if (!strncmp(action, "usb.", 4)) {
		do_usb(state, action, options);
	} else if (!strncmp(action, "wifi.", 5)) {
		do_wifi(state, action, options, &next);
	} else if (!strncmp(action, "vibration.", 10)) {
		do_vibration(state, action, options, &next);
	} else if (!strcmp(action, "dnd") || !strcmp(action, "importance") ||
		   !strcmp(action, "bypass")) {
		do_notification(state, action, options);
	} else if (!strcmp(action, "governor") || !strcmp(action, "log_level") ||
		   !strcmp(action, "console_level") || !strcmp(action, "rescan") ||
		   !strcmp(action, "zone") || !strcmp(action, "shift_time") ||
		   !strcmp(action, "clear_pin")) {
		do_service(state, action, options);
	} else if (!strcmp(action, "theme")) {
		choose_theme(state, argument_string(options, "name"));
	} else if (!strcmp(action, "wallpaper")) {
		choose_wallpaper(state, argument_string(options, "name"));
	} else if (!strcmp(action, "language")) {
		choose_language(state, argument_string(options, "name"));
	} else if (!strcmp(action, "bluetooth")) {
		const char *adapter = argument_string(options, "adapter");
		const char *method = argument_string(options, "method");
		const ipcbus_value *arguments = ipcbus_value_get(options, "arguments");
		ipcbus_value *copy = NULL;

		if (!adapter || !method)
			return errno = EINVAL, -1;
		if (arguments && ipcbus_value_type(arguments) != IPCBUS_TYPE_NULL &&
		    !(copy = script_tree_clone(arguments)))
			return -1;
		if (settings_bluetooth_call(&state->bluetooth, adapter, method, copy) < 0)
			snprintf(state->status, sizeof(state->status), "%s", strerror(errno));
		else
			state->status[0] = 0;
		ipcbus_value_free(copy);
	} else {
		do_preference(state, action, options);
	}
	result->value = ipcbus_value_string(next);
	return result->value ? 0 : -1;
}

static void pin_submit(struct settings_state *state, const char **next)
{
	char pin[SETTINGS_PIN_MAX_LENGTH + 1U] = {0};
	shell_prefs previous = state->prefs;
	int result = settings_pin_entry_submit(&state->pin, pin, sizeof(pin));

	if (result < 0) {
		status_error(state, "PIN", errno);
		return;
	}
	if (result != SETTINGS_PIN_SUBMIT_COMPLETE)
		return;
	if (settings_preferences_set_pin(&state->prefs, pin) < 0) {
		int error = errno ? errno : EIO;

		explicit_bzero(pin, sizeof(pin));
		state->prefs = previous;
		status_error(state, "PIN", error);
	} else {
		explicit_bzero(pin, sizeof(pin));
		(void)commit(state, &previous);
	}
	state->keep_status = state->status[0] != 0;
	*next = "done";
}

static void cutout_submit(struct settings_state *state, const char **next)
{
	shell_prefs previous = state->prefs;
	int result = settings_cutout_entry_submit(&state->cutout, &state->prefs);

	if (result < 0) {
		status_error(state, "Cutout", errno);
		return;
	}
	if (result != SETTINGS_CUTOUT_SUBMIT_COMPLETE)
		return;
	(void)commit(state, &previous);
	state->keep_status = state->status[0] != 0;
	*next = "done";
}

/* One key of the number entry pages; the digits typed stay in the C entry models. */
static void entry_key(struct settings_state *state, const char *key, const char **next)
{
	bool pin = state->view == VIEW_PIN;

	if (pin ? !settings_pin_entry_active(&state->pin) :
	    !settings_cutout_entry_active(&state->cutout))
		return;
	if (key[0] >= '0' && key[0] <= '9' && !key[1]) {
		if (pin)
			(void)settings_pin_entry_digit(&state->pin, (unsigned)(key[0] - '0'));
		else
			(void)settings_cutout_entry_digit(&state->cutout, (unsigned)(key[0] - '0'));
	} else if (!strcmp(key, "backspace")) {
		if (pin)
			(void)settings_pin_entry_backspace(&state->pin);
		else
			(void)settings_cutout_entry_backspace(&state->cutout);
	} else if (!strcmp(key, "sign")) {
		if (!pin)
			(void)settings_cutout_entry_toggle_sign(&state->cutout);
	} else if (!strcmp(key, "submit")) {
		if (pin)
			pin_submit(state, next);
		else
			cutout_submit(state, next);
	}
}

static void pin_clicked(lv_event_t *event)
{
	struct settings_state *state = pin_owner;
	const char *next = "";

	if (!state || state->view != VIEW_PIN)
		return;
	entry_key(state, lv_event_get_user_data(event), &next);
	sync_ime(state);
	emit(state, next[0] ? "entry-done" : "entry");
}

/*
 * settings.entry(key): describes what the entry page shows, after pressing a key
 * of the cutout page; the PIN keys never come this way.
 */
static int api_entry(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *key = ipcbus_value_as_string(args[0].value, NULL);
	const char *next = "";
	ipcbus_value *map;

	(void)count;
	if (!state || !key || (state->view != VIEW_PIN && state->view != VIEW_CUTOUT))
		return errno = EINVAL, -1;
	if (state->view == VIEW_CUTOUT)
		entry_key(state, key, &next);
	sync_ime(state);
	build_failed = false;
	map = new_map();
	put_s(map, "next", next);
	if (state->view == VIEW_PIN) {
		put_b(map, "unavailable", state->pin_unavailable);
		put_b(map, "confirm", state->pin.stage == SETTINGS_PIN_STAGE_CONFIRM);
		put_i(map, "length", (int64_t)strlen(state->pin.input));
		put_i(map, "feedback", state->pin.feedback);
	} else {
		put_i(map, "stage", state->cutout.stage);
		put_s(map, "input", state->cutout.input);
		put_b(map, "signed", settings_cutout_entry_signed(&state->cutout));
		put_i(map, "feedback", state->cutout.feedback);
	}
	put_s(map, "status", state->status);
	if (build_failed || !map) {
		ipcbus_value_free(map);
		return errno = ENOMEM, -1;
	}
	result->value = map;
	return 0;
}

static bool key_digit(uint16_t code, char *digit)
{
	static const uint16_t keypad[] = {KEY_KP0, KEY_KP1, KEY_KP2, KEY_KP3, KEY_KP4,
		KEY_KP5, KEY_KP6, KEY_KP7, KEY_KP8, KEY_KP9};

	if (code >= KEY_1 && code <= KEY_0) {
		*digit = code == KEY_0 ? '0' : (char)('1' + (code - KEY_1));
		return true;
	}
	for (size_t i = 0; i < sizeof(keypad) / sizeof(*keypad); i++)
		if (keypad[i] == code) {
			*digit = (char)('0' + i);
			return true;
		}
	return false;
}

/* Typing on the PIN and cutout pages; the key never reaches the script. */
static bool entry_event(struct settings_state *state, const struct window_event *event)
{
	uint16_t code = event->input.input_code;
	bool pin = state->view == VIEW_PIN;
	const char *next = "";
	char key[10] = "";

	if (event->input.input_type != EV_KEY ||
	    (pin ? !settings_pin_entry_active(&state->pin) :
	     state->view != VIEW_CUTOUT || !settings_cutout_entry_active(&state->cutout)))
		return false;
	if (code == KEY_BACKSPACE)
		strlcpy(key, "backspace", sizeof(key));
	else if (code == KEY_ENTER || code == KEY_KPENTER)
		strlcpy(key, "submit", sizeof(key));
	else if (!pin && (code == KEY_MINUS || code == KEY_KPMINUS))
		strlcpy(key, "sign", sizeof(key));
	else if (!key_digit(code, key))
		return false;
	/* Releases are taken with their presses; only backspace repeats. */
	if (event->input.input_value == 1 ||
	    (event->input.input_value == 2 && code == KEY_BACKSPACE)) {
		entry_key(state, key, &next);
		sync_ime(state);
		emit(state, next[0] ? "entry-done" : "entry");
	}
	explicit_bzero(key, sizeof(key));
	return true;
}

static bool window_event(const struct window_event *event, void *opaque)
{
	struct settings_state *state = opaque;

	if (event->window_id != WINDOW_UAPI_ID_AUTO)
		state->window_id = event->window_id;
	switch (event->type) {
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		__atomic_store_n(&settings_foreground, true, __ATOMIC_RELEASE);
		if (state->view == VIEW_VIBRATION)
			vibration_start(state);
		sync_ime(state);
		emit(state, "focus");
		return false;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		__atomic_store_n(&settings_foreground, false, __ATOMIC_RELEASE);
		settings_vibration_suspend();
		sync_ime(state);
		emit(state, "blur");
		return false;
	case WINDOW_EVENT_KEYBOARD_KEY:
	case WINDOW_EVENT_POINTER_ENTER:
	case WINDOW_EVENT_POINTER_LEAVE:
	case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:
	case WINDOW_EVENT_POINTER_AXIS:
	case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_TOUCH_DOWN:
	case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		if (settings_live_information_observe(&state->information, event) > 0 &&
		    state->view == VIEW_INPUT)
			emit(state, "input");
		break;
	default:
		return false;
	}
	return event->type == WINDOW_EVENT_KEYBOARD_KEY && entry_event(state, event);
}

/* The lock and its PIN are preferences: they change outside of this window too. */
static void prefs_changed(int bus, int watch, const ipcbus_message *message, void *opaque)
{
	struct settings_state *state = opaque;

	(void)bus;
	(void)watch;
	if (shell_prefs_changed(message))
		state->prefs_dirty = true;
}

static void services_open(struct settings_state *state)
{
	settings_services_init();
	if (settings_services_state()->bus >= 0)
		(void)shell_prefs_watch(settings_services_state()->bus, prefs_changed, state);
	watch(state, &state->bus_watch, settings_services_state()->bus, "settings.bus");
}

/* settings.poll(): the SETTINGS_DIRTY_* sources that changed. */
static int api_poll(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct settings_state *state = script_call_data(script);
	int dirty;

	(void)args;
	(void)count;
	if (!state)
		return errno = EINVAL, -1;
	dirty = settings_services_poll();
	if (dirty < 0) {
		unwatch(state, &state->bus_watch);
		settings_services_destroy();
		services_open(state);
		dirty = 0;
	}
	if (state->prefs_dirty)
		dirty |= SETTINGS_DIRTY_SECRET;
	state->prefs_dirty = false;
	result->value = ipcbus_value_int(dirty);
	return result->value ? 0 : -1;
}

/* settings.changed(source): whether a page's own connection brought anything new. */
static int api_changed(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *source = ipcbus_value_as_string(args[0].value, NULL);
	bool changed = false;

	(void)count;
	if (!state || !source)
		return errno = EINVAL, -1;
	if (!strcmp(source, "bluetooth") && state->view == VIEW_BLUETOOTH &&
	    state->bluetooth.bus >= 0) {
		if (ipcbus_poll(state->bluetooth.bus, 0) < 0 && errno != EINTR) {
			bluetooth_stop(state);
			changed = true;
		} else {
			changed = settings_bluetooth_refresh(&state->bluetooth) != 0;
		}
	} else if (!strcmp(source, "usb") && state->view == VIEW_USB && state->usb.bus >= 0) {
		/* A connection that ended stays readable: drop it and let the page open another. */
		if (ipcbus_poll(state->usb.bus, 0) < 0 && errno != EINTR) {
			usb_clear(state);
			changed = true;
		} else {
			changed = settings_gadget_refresh(&state->usb);
		}
	} else if (!strcmp(source, "vibration")) {
		changed = settings_vibration_poll() > 0;
	}
	result->value = ipcbus_value_bool(changed);
	return result->value ? 0 : -1;
}

static const script_api settings_apis[] = {
	{"settings.view", "s", '-', api_view},
	{"settings.get", "s", 'v', api_get},
	{"settings.do", "sv?", 'v', api_do},
	{"settings.entry", "s", 'v', api_entry},
	{"settings.poll", "", 'v', api_poll},
	{"settings.changed", "s", 'v', api_changed},
};

static void settings_fini(void *opaque)
{
	struct settings_state *state = opaque;

	if (!state)
		return;
	__atomic_store_n(&settings_foreground, false, __ATOMIC_RELEASE);
	if (state->window_watch && state->host->unwatch_window)
		(void)state->host->unwatch_window(state->host->ctx, state->window_watch);
	change_view(state, VIEW_OTHER);
	pin_owner = NULL;
	settings_vibration_suspend();
	settings_vibration_destroy();
	settings_vibration_set_foreground_check(NULL);
	usb_clear(state);
	bluetooth_stop(state);
	unwatch(state, &state->bus_watch);
	settings_services_destroy();
	settings_row_menu_destroy(&state->menu);
	settings_live_information_destroy(&state->information);
	explicit_bzero(state, sizeof(*state));
	free(state);
}

static bool vibration_foreground(void)
{
	return __atomic_load_n(&settings_foreground, __ATOMIC_ACQUIRE);
}

static bool vibration_intensity_allowed(void *opaque, unsigned intensity)
{
	(void)opaque;
	(void)intensity;
	return settings_vibration_active() && vibration_foreground();
}

static void reset_rows(void *user)
{
	struct settings_state *state = user;

	settings_row_menu_reset(&state->menu);
}

static void information_back(void *user)
{
	(void)user;
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct settings_state *state;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION || !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	state = calloc(1, sizeof(*state));
	if (!state)
		return -1;
	state->host = host;
	pin_owner = state;
	state->bluetooth.bus = -1;
	state->bluetooth_subscription = -1;
	state->usb = (settings_gadget){.bus = -1, .subscription = -1};
	state->image_fd = -1;
	state->read_only = state->removable = true;
	state->window_id = WINDOW_UAPI_ID_AUTO;
	settings_row_menu_init(&state->menu);
	if (settings_live_information_init(&state->information, &state->menu,
		    &settings_posix_backend, reset_rows, state, information_back, state) < 0) {
		pin_owner = NULL;
		free(state);
		return -1;
	}
	shell_prefs_init(&state->prefs);
	if (shell_prefs_load(&state->prefs, NULL) < 0) {
		status_error(state, "Load settings", errno);
		state->keep_status = true;
	}
	gui_i18n_init_from_prefs(&state->prefs);
	/* There is no window yet; output_sync() runs once the pages ask for data. */
	services_open(state);
	settings_vibration_init();
	settings_vibration_set_foreground_check(vibration_foreground);
	settings_vibration_set_intensity_policy(vibration_intensity_allowed, NULL);
	if ((host->watch_window &&
	     host->watch_window(host->ctx, window_event, state, &state->window_watch) < 0) ||
	    host->register_apis(host->ctx, settings_apis,
		    sizeof(settings_apis) / sizeof(*settings_apis), state) < 0) {
		settings_fini(state);
		return -1;
	}
	if (fini_out)
		*fini_out = settings_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
