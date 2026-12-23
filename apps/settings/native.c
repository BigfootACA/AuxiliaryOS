/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native model bridge for the settings XML application. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/bus.h>
#include <gui/i18n.h>
#include <gui/shell-prefs.h>
#include <gui/theme-pack.h>
#include <gui/wallpaper-client.h>
#include <ipcbus.h>
#include <poll.h>
#include <script/script.h>
#include <backlight.h>
#include <settings-private.h>
#include <services.h>
#include <bluetooth.h>
#include <datetime.h>
#include <preferences.h>
#include <vibration.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

struct settings_state {
	settings_model model;
	settings_bluetooth bluetooth;
	shell_prefs prefs;
	const struct aux_app_native_host *host;
	uint64_t bus_watch;
	uint64_t input_sequence;
	const struct aux_app_native_host *vibration_host;
	volatile bool vibration_stop;
	bool active;
	bool model_ready;
};

enum settings_vibration_work_kind {
	SETTINGS_VIBRATION_WORK_START,
	SETTINGS_VIBRATION_WORK_SINGLE,
	SETTINGS_VIBRATION_WORK_PATTERN,
};

struct settings_vibration_work {
	struct settings_state *state;
	enum settings_vibration_work_kind kind;
};

static struct settings_state *settings_vibration_state;

static bool settings_vibration_foreground(void)
{
	const struct settings_state *state = settings_vibration_state;

	return state && state->active && !state->vibration_stop;
}

static bool settings_vibration_intensity_allowed(void *opaque, unsigned intensity)
{
	(void)intensity;
	(void)opaque;
	return settings_vibration_foreground();
}

static int settings_vibration_work(void *opaque, char **result, size_t *length)
{
	struct settings_vibration_work *work = opaque;
	struct settings_state *state = work ? work->state : NULL;
	int error = 0;

	if (!state || state->vibration_stop) {
		error = ECANCELED;
		goto done;
	}
	switch (work->kind) {
	case SETTINGS_VIBRATION_WORK_START:
		error = settings_vibration_activate() < 0 ? errno : 0;
		break;
	case SETTINGS_VIBRATION_WORK_SINGLE:
		error = settings_vibration_play_single() < 0 ? errno : 0;
		break;
	case SETTINGS_VIBRATION_WORK_PATTERN:
		error = settings_vibration_play_pattern(settings_vibration_now_ms()) < 0 ?
			errno : 0;
		while (!error && !state->vibration_stop) {
			int tick = settings_vibration_tick(settings_vibration_now_ms());

			if (tick <= 0) {
				if (tick < 0)
					error = errno;
				break;
			}
			usleep(20000);
		}
		if (!error && state->vibration_stop)
			error = ECANCELED;
		break;
	}
done:
	if (result)
		*result = NULL;
	if (length)
		*length = 0;
	free(work);
	return error;
}

static void settings_vibration_stop(void *opaque)
{
	struct settings_state *state = opaque;

	if (!state)
		return;
	state->vibration_stop = true;
	settings_vibration_suspend();
}

static void settings_watch_bus(struct settings_state *state)
{
	settings_services *services;

	if (!state || !state->host || !state->host->watch_fd)
		return;
	if (state->bus_watch && state->host->unwatch_fd) {
		(void)state->host->unwatch_fd(state->host->ctx, state->bus_watch);
		state->bus_watch = 0;
	}
	if (!state->active)
		return;
	services = settings_services_state();
	if (services->bus >= 0)
		(void)state->host->watch_fd(state->host->ctx, services->bus,
			POLLIN | POLLERR | POLLHUP, "settings.bus", NULL,
			&state->bus_watch);
}

static int value_set(ipcbus_value *map, const char *key, ipcbus_value *value)
{
	if (!value || ipcbus_value_set(map, key, value) < 0) {
		ipcbus_value_free(value);
		return -1;
	}
	return 0;
}

static int map_string(ipcbus_value *map, const char *key, const char *text)
{
	return value_set(map, key, ipcbus_value_string(text ? text : ""));
}

static int map_int(ipcbus_value *map, const char *key, int64_t value)
{
	return value_set(map, key, ipcbus_value_int(value));
}

static int map_bool(ipcbus_value *map, const char *key, bool value)
{
	return value_set(map, key, ipcbus_value_bool(value));
}

static int settings_save_prefs(struct settings_state *state,
			       const shell_prefs *previous)
{
	if (shell_prefs_save(&state->prefs, NULL) == 0)
		return 0;
	if (previous)
		state->prefs = *previous;
	return -1;
}

static int settings_refresh_model(struct settings_state *state)
{
	if (!state->model_ready) {
		if (settings_model_init(&state->model, &settings_posix_backend, NULL,
				SETTINGS_THEME_DARK, GUI_THEME_DESKTOP) < 0)
			return -1;
		state->model_ready = true;
	}
	(void)settings_model_refresh(&state->model, SETTINGS_PAGE_NETWORK);
	(void)settings_model_refresh(&state->model, SETTINGS_PAGE_SYSTEM);
	return 0;
}

static void settings_refresh_wallpaper(struct settings_state *state)
{
	gui_wallpaper_state wallpaper;
	int bus;

	if (!state || (bus = gui_bus()) < 0 ||
	    gui_wallpaper_read(bus, &wallpaper) < 0)
		return;
	state->prefs.wallpaper = wallpaper.image ?
		SHELL_PREFS_WALLPAPER_AUTO : wallpaper.preset;
}

static ipcbus_value *settings_prefs_value(const shell_prefs *prefs)
{
	ipcbus_value *map = ipcbus_value_map();

	if (!map)
		return NULL;
	if (map_string(map, "mode", shell_prefs_mode_name(prefs->mode)) < 0 ||
	    map_string(map, "theme", shell_prefs_theme_name(prefs->theme)) < 0 ||
	    map_string(map, "theme_pack", prefs->theme_pack) < 0 ||
	    map_string(map, "nav", shell_prefs_nav_name(prefs->nav)) < 0 ||
	    map_int(map, "gesture_sensitivity", prefs->gesture_sensitivity) < 0 ||
	    map_bool(map, "gesture_handle_visible", prefs->gesture_handle_visible) < 0 ||
	    map_bool(map, "gesture_immersive", prefs->gesture_immersive) < 0 ||
	    map_int(map, "gesture_edge_width_dp", prefs->gesture_edge_width_dp) < 0 ||
	    map_string(map, "wallpaper", shell_prefs_wallpaper_name(prefs->wallpaper)) < 0 ||
	    map_int(map, "dpi", prefs->dpi) < 0 ||
	    map_int(map, "cutout_x", prefs->cutout_x) < 0 ||
	    map_int(map, "cutout_y", prefs->cutout_y) < 0 ||
	    map_int(map, "cutout_w", prefs->cutout_w) < 0 ||
	    map_int(map, "cutout_h", prefs->cutout_h) < 0 ||
	    map_bool(map, "lock_enabled", prefs->lock_enabled) < 0 ||
	    map_bool(map, "pin_configured", prefs->lock_pin_hash[0] != 0) < 0 ||
	    map_int(map, "idle_lock_sec", prefs->idle_lock_sec) < 0 ||
	    map_string(map, "language", prefs->language) < 0 ||
	    map_int(map, "brightness", prefs->brightness) < 0 ||
	    map_int(map, "pointer_speed", prefs->pointer_speed) < 0 ||
	    map_bool(map, "show_fps", prefs->show_fps) < 0) {
		ipcbus_value_free(map);
		return NULL;
	}
	return map;
}

static ipcbus_value *settings_network_value(const settings_model *model)
{
	ipcbus_value *array = ipcbus_value_array();

	if (!array)
		return NULL;
	for (size_t i = 0; i < model->network.count; i++) {
		const settings_network_interface *item = &model->network.interfaces[i];
		ipcbus_value *map = ipcbus_value_map();
		char mac[24] = "";

		if (!map)
			goto fail;
		if (item->mac_valid)
			snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x",
				 item->mac[0], item->mac[1], item->mac[2], item->mac[3],
				 item->mac[4], item->mac[5]);
		if (map_string(map, "name", item->name) < 0 ||
		    map_bool(map, "up", !!(item->flags & 1U)) < 0 ||
		    map_bool(map, "running", !!(item->flags & 64U)) < 0 ||
		    map_int(map, "mtu", item->mtu) < 0 ||
		    map_string(map, "ipv4", item->address_valid ? item->ipv4 : "") < 0 ||
		    map_string(map, "netmask", item->address_valid ? item->netmask : "") < 0 ||
		    map_string(map, "mac", mac) < 0 ||
		    ipcbus_value_append(array, map) < 0) {
			ipcbus_value_free(map);
			goto fail;
		}
	}
	return array;
fail:
	ipcbus_value_free(array);
	return NULL;
}

static ipcbus_value *settings_system_value(const settings_model *model)
{
	const settings_system_info *info = &model->system;
	ipcbus_value *map = ipcbus_value_map();

	if (!map)
		return NULL;
	if (map_string(map, "sysname", info->sysname) < 0 ||
	    map_string(map, "nodename", info->nodename) < 0 ||
	    map_string(map, "release", info->release) < 0 ||
	    map_string(map, "version", info->version) < 0 ||
	    map_string(map, "machine", info->machine) < 0 ||
	    map_string(map, "cpu_name", info->cpu_name) < 0 ||
	    map_int(map, "memory_total_kib", info->memory_total_kib) < 0 ||
	    map_int(map, "memory_free_kib", info->memory_free_kib) < 0 ||
	    map_int(map, "memory_available_kib", info->memory_available_kib) < 0 ||
	    map_int(map, "cpu_count", info->cpu_count) < 0) {
		ipcbus_value_free(map);
		return NULL;
	}
	return map;
}

static ipcbus_value *settings_input_value(const settings_model *model)
{
	ipcbus_value *array = ipcbus_value_array();

	if (!array)
		return NULL;
	for (size_t i = 0; i < model->input_source_count; i++) {
		const settings_input_source *source = &model->input_sources[i];
		ipcbus_value *item = ipcbus_value_map();

		if (!item || map_int(item, "kind", source->kind) < 0 ||
		    map_int(item, "bustype", source->bustype) < 0 ||
		    map_int(item, "vendor", source->vendor) < 0 ||
		    map_int(item, "product", source->product) < 0 ||
		    map_int(item, "version", source->version) < 0 ||
		    map_int(item, "timestamp_ms", source->timestamp_ms) < 0 ||
		    map_int(item, "sequence", source->sequence) < 0 ||
		    map_int(item, "events", source->events) < 0 ||
		    map_string(item, "label", settings_input_kind_name(source->kind)) < 0 ||
		    ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			ipcbus_value_free(array);
			return NULL;
		}
	}
	return array;
}

static ipcbus_value *settings_vibration_value(void)
{
	ipcbus_value *map = ipcbus_value_map();

	if (!map || map_bool(map, "available", settings_vibration_available()) < 0 ||
	    map_bool(map, "active", settings_vibration_active()) < 0 ||
	    map_bool(map, "scanning", settings_vibration_scanning()) < 0 ||
	    map_int(map, "error", settings_vibration_error()) < 0 ||
	    map_int(map, "probe_error", settings_vibration_probe_error()) < 0 ||
	    map_int(map, "open_error", settings_vibration_open_error()) < 0 ||
	    map_int(map, "operation_error", settings_vibration_operation_error()) < 0 ||
	    map_int(map, "intensity", settings_vibration_intensity()) < 0 ||
	    map_string(map, "device", settings_vibration_device_name()) < 0) {
		ipcbus_value_free(map);
		return NULL;
	}
	return map;
}

static ipcbus_value *settings_wifi_value(void)
{
	const settings_wifi *wifi = &settings_services_state()->wifi;
	ipcbus_value *map = ipcbus_value_map();
	ipcbus_value *aps = ipcbus_value_array();

	if (!map || !aps)
		goto fail;
	for (size_t i = 0; i < wifi->count; i++) {
		const settings_wifi_ap *ap = &wifi->aps[i];
		ipcbus_value *item = ipcbus_value_map();

		if (!item)
			goto fail;
		if (map_string(item, "ssid", ap->ssid) < 0 ||
		    map_int(item, "frequency", ap->frequency) < 0 ||
		    map_int(item, "signal_mbm", ap->signal_mbm) < 0 ||
		    map_string(item, "security", ap->security) < 0 ||
		    map_bool(item, "open", ap->open) < 0 ||
		    ipcbus_value_append(aps, item) < 0) {
			ipcbus_value_free(item);
			goto fail;
		}
	}
	if (map_bool(map, "present", wifi->present) < 0 ||
	    map_bool(map, "valid", wifi->valid) < 0 ||
	    map_bool(map, "results_valid", wifi->results_valid) < 0 ||
	    map_bool(map, "scanning", wifi->scanning) < 0 ||
	    map_bool(map, "claimed", wifi->claimed) < 0 ||
	    map_bool(map, "authorized", wifi->authorized) < 0 ||
	    map_int(map, "error", wifi->error) < 0 ||
	    map_string(map, "interface", wifi->interface) < 0 ||
	    map_string(map, "state", wifi->state) < 0 ||
	    map_string(map, "authentication", wifi->authentication) < 0 ||
	    map_string(map, "ssid", wifi->ssid) < 0 ||
	    value_set(map, "aps", aps) < 0)
		goto fail;
	return map;
fail:
	ipcbus_value_free(aps);
	ipcbus_value_free(map);
	return NULL;
}

static ipcbus_value *settings_dvfs_value(void)
{
	const settings_services *services = settings_services_state();
	ipcbus_value *array = ipcbus_value_array();

	if (!array)
		return NULL;
	for (size_t i = 0; i < services->dvfs_count; i++) {
		const settings_dvfs_policy *policy = &services->dvfs[i];
		ipcbus_value *item = ipcbus_value_map();

		if (!item)
			goto fail;
		if (map_string(item, "device", policy->device) < 0 ||
		    map_string(item, "governor", policy->governor) < 0 ||
		    map_string(item, "available", policy->available) < 0 ||
		    map_int(item, "min", policy->min) < 0 ||
		    map_int(item, "max", policy->max) < 0 ||
		    map_int(item, "current", policy->current) < 0 ||
		    map_bool(item, "devfreq", policy->devfreq) < 0 ||
		    ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			goto fail;
		}
	}
	return array;
fail:
	ipcbus_value_free(array);
	return NULL;
}

static ipcbus_value *settings_boot_value(void)
{
	const settings_services *services = settings_services_state();
	ipcbus_value *map = ipcbus_value_map();
	ipcbus_value *entries = ipcbus_value_array();

	if (!map || !entries)
		goto fail;
	for (size_t i = 0; i < services->boot_count; i++) {
		const settings_boot_entry *entry = &services->boot[i];
		ipcbus_value *item = ipcbus_value_map();

		if (!item)
			goto fail;
		if (map_string(item, "id", entry->id) < 0 ||
		    map_string(item, "title", entry->title) < 0 ||
		    map_string(item, "detail", entry->detail) < 0 ||
		    map_string(item, "version", entry->version) < 0 ||
		    map_string(item, "backend", entry->backend) < 0 ||
		    map_bool(item, "efi", entry->efi) < 0 ||
		    map_bool(item, "bad", entry->bad) < 0 ||
		    ipcbus_value_append(entries, item) < 0) {
			ipcbus_value_free(item);
			goto fail;
		}
	}
	if (map_bool(map, "present", services->boot_present) < 0 ||
	    map_int(map, "generation", services->boot_generation) < 0 ||
	    value_set(map, "entries", entries) < 0)
		goto fail;
	return map;
fail:
	ipcbus_value_free(entries);
	ipcbus_value_free(map);
	return NULL;
}

static ipcbus_value *settings_firmware_value(void)
{
	const settings_smbios *info = &settings_services_state()->smbios;
	ipcbus_value *map = ipcbus_value_map();

	if (!map)
		return NULL;
	if (map_bool(map, "present", info->present) < 0 ||
	    map_bool(map, "valid", info->valid) < 0 ||
	    map_string(map, "source", info->source) < 0 ||
	    map_int(map, "table_size", info->table_size) < 0 ||
	    map_bool(map, "release_valid", info->release_valid) < 0 ||
	    map_int(map, "release_major", info->release_major) < 0 ||
	    map_int(map, "release_minor", info->release_minor) < 0 ||
	    map_string(map, "bios_vendor", info->bios_vendor) < 0 ||
	    map_string(map, "bios_version", info->bios_version) < 0 ||
	    map_string(map, "system_vendor", info->system_vendor) < 0 ||
	    map_string(map, "product", info->product) < 0 ||
	    map_string(map, "version", info->version) < 0 ||
	    map_string(map, "serial", info->serial) < 0 ||
	    map_string(map, "board_vendor", info->board_vendor) < 0 ||
	    map_string(map, "board_name", info->board_name) < 0) {
		ipcbus_value_free(map);
		return NULL;
	}
	return map;
}

static ipcbus_value *settings_notifications_value(void)
{
	const settings_services *services = settings_services_state();
	const notification_policy *policy = &services->notifications;
	ipcbus_value *map = ipcbus_value_map();
	ipcbus_value *channels = ipcbus_value_array();

	if (!map || !channels)
		goto fail;
	for (size_t i = 0; i < policy->count; i++) {
		const notification_channel *channel = &policy->channels[i];
		ipcbus_value *item = ipcbus_value_map();

		if (!item)
			goto fail;
		if (map_string(item, "app", channel->app) < 0 ||
		    map_string(item, "category", channel->category) < 0 ||
		    map_int(item, "importance", channel->importance) < 0 ||
		    map_bool(item, "bypass_dnd", channel->bypass_dnd) < 0 ||
		    ipcbus_value_append(channels, item) < 0) {
			ipcbus_value_free(item);
			goto fail;
		}
	}
	if (map_bool(map, "present", services->notifications_present) < 0 ||
	    map_int(map, "error", services->notification_error) < 0 ||
	    map_bool(map, "dnd", policy->dnd) < 0 ||
	    map_bool(map, "dnd_allow_critical", policy->dnd_allow_critical) < 0 ||
	    value_set(map, "channels", channels) < 0)
		goto fail;
	return map;
fail:
	ipcbus_value_free(channels);
	ipcbus_value_free(map);
	return NULL;
}

static ipcbus_value *settings_locales_value(void)
{
	ipcbus_value *array = ipcbus_value_array();

	if (!array)
		return NULL;
	for (size_t i = 0; i < gui_i18n_locale_count(); i++) {
		const gui_i18n_locale_info *locale = gui_i18n_locale_at(i);
		ipcbus_value *item;

		if (!locale)
			continue;
		item = ipcbus_value_map();
		if (!item || map_string(item, "code", locale->code) < 0 ||
		    map_string(item, "name", locale->name) < 0 ||
		    ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			goto fail;
		}
	}
	return array;
fail:
	ipcbus_value_free(array);
	return NULL;
}

static ipcbus_value *settings_timezone_value(void)
{
	ipcbus_value *map = ipcbus_value_map();
	ipcbus_value *zones = ipcbus_value_array();
	int32_t current = 0;
	char label[SETTINGS_DATETIME_ZONE_TEXT_MAX];

	if (!map || !zones)
		goto fail;
	(void)settings_datetime_current_zone(&current);
	if (map_int(map, "current", current) < 0)
		goto fail;
	for (size_t i = 0; i < settings_datetime_zone_count(); i++) {
		int32_t minutes = settings_datetime_zone_at(i);
		ipcbus_value *item = ipcbus_value_map();

		settings_datetime_zone_label(minutes, label, sizeof(label));
		if (!item || map_int(item, "minutes", minutes) < 0 ||
		    map_string(item, "label", label) < 0 ||
		    ipcbus_value_append(zones, item) < 0) {
			ipcbus_value_free(item);
			goto fail;
		}
	}
	if (value_set(map, "zones", zones) < 0)
		goto fail;
	return map;
fail:
	ipcbus_value_free(zones);
	ipcbus_value_free(map);
	return NULL;
}

static ipcbus_value *settings_themes_value(void)
{
	aux_theme_pack_info packs[AUX_THEME_PACK_MAX];
	size_t count = 0;
	ipcbus_value *array = ipcbus_value_array();

	if (!array)
		return NULL;
	if (aux_theme_pack_list(packs, AUX_THEME_PACK_MAX, &count) < 0)
		count = 0;
	for (size_t i = 0; i < count; i++) {
		ipcbus_value *item = ipcbus_value_map();

		if (!item || map_string(item, "id", packs[i].id) < 0 ||
		    map_string(item, "name", packs[i].name) < 0 ||
		    map_string(item, "appearance", shell_prefs_theme_name(packs[i].appearance)) < 0 ||
		    ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			goto fail;
		}
	}
	return array;
fail:
	ipcbus_value_free(array);
	return NULL;
}

static ipcbus_value *settings_packages_value(int bus)
{
	ipcbus_result reply = {.timeout_ms = 1500};
	ipcbus_value *array = ipcbus_value_array();

	if (!array)
		return NULL;
	if (bus >= 0 && ipcbus_call_method(bus, "/system/pkgd", "List", NULL,
					  &reply) == 0 && reply.status >= 0) {
		ipcbus_value *value = script_tree_import(reply.value);

		if (value) {
			ipcbus_value_free(array);
			array = value;
		}
	}
	if (bus >= 0)
		ipcbus_result_release(bus, &reply);
	return array;
}

static int settings_snapshot(struct script *script, script_value *args,
			     size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	settings_services *services;
	ipcbus_value *map, *value;

	(void)args;
	(void)count;
	if (!state)
		return -1;
	if (shell_prefs_load(&state->prefs, NULL) < 0)
		shell_prefs_init(&state->prefs);
	settings_refresh_wallpaper(state);
	(void)settings_refresh_model(state);
	(void)settings_services_poll();
	settings_services_refresh_wifi();
	settings_services_refresh_dvfs();
	settings_services_refresh_log();
	settings_services_refresh_boot();
	settings_services_refresh_smbios();
	settings_services_refresh_secrets();
	settings_services_refresh_blocks();
	settings_services_refresh_notifications();
	(void)settings_bluetooth_refresh(&state->bluetooth);
	services = settings_services_state();
	map = ipcbus_value_map();
	if (!map)
		return -1;
	value = settings_prefs_value(&state->prefs);
	if (!value || value_set(map, "prefs", value) < 0)
		goto fail;
	value = settings_network_value(&state->model);
	if (!value || value_set(map, "network", value) < 0)
		goto fail;
	value = settings_system_value(&state->model);
	if (!value || value_set(map, "system", value) < 0)
		goto fail;
	value = settings_input_value(&state->model);
	if (!value || value_set(map, "input", value) < 0)
		goto fail;
	value = settings_vibration_value();
	if (!value || value_set(map, "vibration", value) < 0)
		goto fail;
	value = settings_wifi_value();
	if (!value || value_set(map, "wifi", value) < 0)
		goto fail;
	value = settings_dvfs_value();
	if (!value || value_set(map, "dvfs", value) < 0)
		goto fail;
	{
		ipcbus_value *log = ipcbus_value_map();
		if (!log || map_bool(log, "present", services->log_present) < 0 ||
		    map_int(log, "level", services->level) < 0 ||
		    map_int(log, "console_level", services->console_level) < 0 ||
		    map_int(log, "size", services->log_size) < 0 ||
		    map_int(log, "capacity", services->log_capacity) < 0 ||
		    value_set(map, "log", log) < 0)
			goto fail;
	}
	value = settings_boot_value();
	if (!value || value_set(map, "boot", value) < 0)
		goto fail;
	value = settings_firmware_value();
	if (!value || value_set(map, "firmware", value) < 0)
		goto fail;
	value = settings_notifications_value();
	if (!value || value_set(map, "notifications", value) < 0)
		goto fail;
	value = settings_timezone_value();
	if (!value || value_set(map, "timezone", value) < 0)
		goto fail;
	value = settings_locales_value();
	if (!value || value_set(map, "locales", value) < 0)
		goto fail;
	value = settings_themes_value();
	if (!value || value_set(map, "themes", value) < 0)
		goto fail;
	value = settings_packages_value(services->bus);
	if (!value || value_set(map, "applications", value) < 0)
		goto fail;
	{
		ipcbus_value *secret = ipcbus_value_map();
		if (!secret || map_bool(secret, "present", services->secret_present) < 0 ||
		    map_int(secret, "error", services->secret_error) < 0 ||
		    map_bool(secret, "migrating", services->secret_migrating) < 0 ||
		    value_set(map, "secret", secret) < 0)
			goto fail;
	}
	{
		ipcbus_value *storage = ipcbus_value_map();
		if (!storage || map_bool(storage, "present", services->blocks_present) < 0 ||
		    map_int(storage, "blocks", services->blocks) < 0 ||
		    value_set(map, "storage", storage) < 0)
			goto fail;
	}
	if (state->bluetooth.state)
		value = script_tree_clone(state->bluetooth.state);
	else
		value = ipcbus_value_map();
	if (!value || value_set(map, "bluetooth", value) < 0)
		goto fail;
	if (map_bool(map, "bluetooth_available", state->bluetooth.state != NULL) < 0)
		goto fail;
	result->value = map;
	return 0;
fail:
	ipcbus_value_free(map);
	errno = ENOMEM;
	return -1;
}

static int settings_observe_input(struct script *script, script_value *args,
				  size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const ipcbus_value *event = args[0].value;
	const ipcbus_value *source;
	struct window_event window = {0};
	int64_t value;

	(void)count;
	(void)result;
	if (!state || !event || ipcbus_value_type(event) != IPCBUS_TYPE_MAP ||
	    !(source = ipcbus_value_get(event, "source")) ||
	    ipcbus_value_type(source) != IPCBUS_TYPE_MAP)
		return errno = EINVAL, -1;
	if (!ipcbus_value_as_int(ipcbus_value_get(source, "kind"), &value))
		return errno = EINVAL, -1;
	window.version = WINDOW_ABI_VERSION;
	window.type = WINDOW_EVENT_TOUCH_DOWN;
	window.flags = WINDOW_EVENT_HAS_SOURCE;
	window.input.source_kind = value;
	if (ipcbus_value_as_int(ipcbus_value_get(source, "bustype"), &value))
		window.input.source_bustype = value;
	if (ipcbus_value_as_int(ipcbus_value_get(source, "vendor"), &value))
		window.input.source_vendor = value;
	if (ipcbus_value_as_int(ipcbus_value_get(source, "product"), &value))
		window.input.source_product = value;
	if (ipcbus_value_as_int(ipcbus_value_get(source, "version"), &value))
		window.input.source_version = value;
	if (ipcbus_value_as_int(ipcbus_value_get(event, "time"), &value))
		window.input.timestamp_ms = value;
	window.input.sequence = ++state->input_sequence;
	if (!state->model_ready && settings_refresh_model(state) < 0)
		return -1;
	return settings_model_observe_input(&state->model, &window) < 0 ? -1 : 0;
}

static int settings_vibration_snapshot(struct script *script, script_value *args,
				       size_t count, script_value *result)
{
	(void)script;
	(void)args;
	(void)count;
	result->value = settings_vibration_value();
	return result->value ? 0 : -1;
}

static int settings_vibration_submit(struct script *script, script_value *args,
				     size_t count, script_value *result,
				     enum settings_vibration_work_kind kind)
{
	struct settings_state *state = script_call_data(script);
	struct settings_vibration_work *work;
	uint64_t id;

	(void)args;
	(void)count;
	(void)result;
	if (!state || !state->vibration_host ||
	    !state->vibration_host->submit_work || state->vibration_stop)
		return errno = EBUSY, -1;
	work = calloc(1, sizeof(*work));
	if (!work)
		return -1;
	work->state = state;
	work->kind = kind;
	if (state->vibration_host->submit_work(state->vibration_host->ctx,
			settings_vibration_work, work, "settings.vibration.done", &id) < 0) {
		free(work);
		return -1;
	}
	return 0;
}

static int settings_vibration_start(struct script *script, script_value *args,
				    size_t count, script_value *result)
{
	return settings_vibration_submit(script, args, count, result,
		SETTINGS_VIBRATION_WORK_START);
}

static int settings_vibration_single(struct script *script, script_value *args,
				     size_t count, script_value *result)
{
	return settings_vibration_submit(script, args, count, result,
		SETTINGS_VIBRATION_WORK_SINGLE);
}

static int settings_vibration_pattern(struct script *script, script_value *args,
				      size_t count, script_value *result)
{
	return settings_vibration_submit(script, args, count, result,
		SETTINGS_VIBRATION_WORK_PATTERN);
}

static int settings_vibration_set_intensity_api(struct script *script,
				       script_value *args, size_t count,
				       script_value *result)
{
	int64_t value;

	(void)script;
	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &value) || value < 1 || value > 100)
		return errno = EINVAL, -1;
	return settings_vibration_set_intensity((unsigned)value);
}

static int settings_set_service_root(struct script *script, script_value *args,
				     size_t count, script_value *result)
{
	const char *root;

	(void)script;
	(void)count;
	(void)result;
	root = ipcbus_value_as_string(args[0].value, NULL);
	if (!root)
		return errno = EINVAL, -1;
	settings_services_destroy();
	if (settings_services_set_root(root) < 0)
		return -1;
	settings_services_init();
	settings_watch_bus(script_call_data(script));
	return 0;
}

static int settings_set_active(struct script *script, script_value *args,
			       size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	bool active;

	(void)count;
	(void)result;
	if (!state || !ipcbus_value_as_bool(args[0].value, &active))
		return errno = EINVAL, -1;
	state->active = active;
	if (!active)
		settings_vibration_suspend();
	settings_watch_bus(state);
	return 0;
}

static int settings_bus_event(struct script *script, script_value *args,
			      size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const ipcbus_value *event;
	const ipcbus_value *id_value, *events_value;
	int64_t id, events;
	int dirty;
	bool reconnect;

	(void)count;
	(void)result;
	event = args[0].value;
	if (!state || !event || ipcbus_value_type(event) != IPCBUS_TYPE_MAP ||
	    !(id_value = ipcbus_value_get(event, "id")) ||
	    !(events_value = ipcbus_value_get(event, "events")) ||
	    !ipcbus_value_as_int(id_value, &id) ||
	    !ipcbus_value_as_int(events_value, &events) || id <= 0)
		return errno = EINVAL, -1;
	if (state->bus_watch != (uint64_t)id)
		return 0;
	dirty = settings_services_poll();
	reconnect = dirty < 0 ||
		(events & (POLLHUP | POLLERR | POLLNVAL)) != 0;
	if (!reconnect)
		return 0;
	if (state->host && state->host->unwatch_fd) {
		(void)state->host->unwatch_fd(state->host->ctx, state->bus_watch);
		state->bus_watch = 0;
	}
	settings_services_destroy();
	settings_services_init();
	settings_watch_bus(state);
	return 0;
}

static int settings_set_theme(struct script *script, script_value *args,
			      size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *text;
	shell_prefs previous;
	shell_prefs_theme theme;
	aux_theme_pack_info packs[AUX_THEME_PACK_MAX];
	size_t pack_count = 0;

	(void)count;
	(void)result;
	text = ipcbus_value_as_string(args[0].value, NULL);
	if (!state || !text) {
		errno = EINVAL;
		return -1;
	}
	previous = state->prefs;
	if (!shell_prefs_parse_theme(text, &theme)) {
		state->prefs.theme = theme;
		strlcpy(state->prefs.theme_pack, shell_prefs_theme_pack_default(theme),
			sizeof(state->prefs.theme_pack));
	} else {
		if (aux_theme_pack_list(packs, AUX_THEME_PACK_MAX, &pack_count) < 0)
			goto invalid;
		for (size_t i = 0; i < pack_count; i++) {
			if (strcmp(packs[i].id, text))
				continue;
			strlcpy(state->prefs.theme_pack, packs[i].id,
					sizeof(state->prefs.theme_pack));
			state->prefs.theme = packs[i].appearance;
			return settings_save_prefs(state, &previous);
		}
		goto invalid;
	}
	return settings_save_prefs(state, &previous);
invalid:
	state->prefs = previous;
	errno = EINVAL;
	return -1;
}

static int settings_set_nav(struct script *script, script_value *args,
			    size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *text;
	shell_prefs previous;
	shell_prefs_nav nav;

	(void)count;
	(void)result;
	text = ipcbus_value_as_string(args[0].value, NULL);
	if (!state || !text || shell_prefs_parse_nav(text, &nav)) {
		errno = EINVAL;
		return -1;
	}
	previous = state->prefs;
	state->prefs.nav = nav;
	return settings_save_prefs(state, &previous);
}

static int settings_set_mode(struct script *script, script_value *args,
			     size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *text;
	shell_prefs previous;
	shell_prefs_mode mode;

	(void)count;
	(void)result;
	text = ipcbus_value_as_string(args[0].value, NULL);
	if (!state || !text || shell_prefs_parse_mode(text, &mode)) {
		errno = EINVAL;
		return -1;
	}
	previous = state->prefs;
	state->prefs.mode = mode;
	return settings_save_prefs(state, &previous);
}

static int settings_set_wallpaper(struct script *script, script_value *args,
				  size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *text;
	shell_prefs previous;
	shell_prefs_wallpaper wallpaper;
	gui_wallpaper_state current, updated;
	bool changed;
	int bus;

	(void)count;
	(void)result;
	text = ipcbus_value_as_string(args[0].value, NULL);
	if (!state || !text || shell_prefs_parse_wallpaper(text, &wallpaper)) {
		errno = EINVAL;
		return -1;
	}
	bus = gui_bus();
	if (bus < 0 || gui_wallpaper_read(bus, &current) < 0 ||
	    gui_wallpaper_set_preset(bus, current.id, wallpaper, &updated,
				      &changed) < 0)
		return -1;
	(void)changed;
	previous = state->prefs;
	state->prefs.wallpaper = updated.preset;
	return settings_save_prefs(state, &previous);
}

static int settings_set_int_pref(struct script *script, script_value *args,
				 size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *key;
	int64_t value;
	shell_prefs previous;

	(void)count;
	(void)result;
	key = ipcbus_value_as_string(args[0].value, NULL);
	if (!state || !key || !ipcbus_value_as_int(args[1].value, &value)) {
		errno = EINVAL;
		return -1;
	}
	previous = state->prefs;
	if (!strcmp(key, "dpi")) {
		if (value < SHELL_PREFS_DPI_MIN || value > SHELL_PREFS_DPI_MAX)
			goto invalid;
		state->prefs.dpi = value;
	} else if (!strcmp(key, "brightness")) {
		if (value < SHELL_PREFS_BRIGHTNESS_MIN || value > SHELL_PREFS_BRIGHTNESS_MAX)
			goto invalid;
		state->prefs.brightness = value;
		if (settings_backlight_apply_output(0, (uint32_t)value) < 0)
			(void)settings_backlight_apply(NULL, (uint32_t)value);
	} else if (!strcmp(key, "pointer_speed")) {
		if (value < SHELL_PREFS_POINTER_SPEED_MIN || value > SHELL_PREFS_POINTER_SPEED_MAX)
			goto invalid;
		state->prefs.pointer_speed = value;
	} else if (!strcmp(key, "gesture_sensitivity")) {
		if (value < 0 || value > 2)
			goto invalid;
		state->prefs.gesture_sensitivity = value;
	} else if (!strcmp(key, "gesture_edge_width_dp")) {
		if (value < SHELL_PREFS_GESTURE_EDGE_MIN ||
		    value > SHELL_PREFS_GESTURE_EDGE_MAX)
			goto invalid;
		state->prefs.gesture_edge_width_dp = value;
	} else if (!strcmp(key, "idle_lock_sec")) {
		if (value < 0 || !settings_preferences_idle_lock_option_for_seconds(value))
			goto invalid;
		state->prefs.idle_lock_sec = value;
	} else {
		goto invalid;
	}
	return settings_save_prefs(state, &previous);
invalid:
	state->prefs = previous;
	errno = EINVAL;
	return -1;
}

static int settings_set_bool_pref(struct script *script, script_value *args,
				  size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *key;
	bool value;
	shell_prefs previous;

	(void)count;
	(void)result;
	key = ipcbus_value_as_string(args[0].value, NULL);
	if (!state || !key || !ipcbus_value_as_bool(args[1].value, &value)) {
		errno = EINVAL;
		return -1;
	}
	previous = state->prefs;
	if (!strcmp(key, "show_fps"))
		state->prefs.show_fps = value;
	else if (!strcmp(key, "lock_enabled"))
		state->prefs.lock_enabled = value;
	else if (!strcmp(key, "gesture_handle_visible"))
		state->prefs.gesture_handle_visible = value;
	else if (!strcmp(key, "gesture_immersive"))
		state->prefs.gesture_immersive = value;
	else
		goto invalid;
	return settings_save_prefs(state, &previous);
invalid:
	state->prefs = previous;
	errno = EINVAL;
	return -1;
}

static int settings_set_language(struct script *script, script_value *args,
				 size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *text;
	shell_prefs previous;
	const gui_i18n_locale_info *locale = NULL;

	(void)count;
	(void)result;
	text = ipcbus_value_as_string(args[0].value, NULL);
	if (!state || !text || strlen(text) >= sizeof(state->prefs.language)) {
		errno = EINVAL;
		return -1;
	}
	for (size_t i = 0; i < gui_i18n_locale_count(); i++) {
		const gui_i18n_locale_info *candidate = gui_i18n_locale_at(i);
		if (candidate && candidate->code && !strcmp(candidate->code, text)) {
			locale = candidate;
			break;
		}
	}
	if (!locale)
		return errno = EINVAL, -1;
	previous = state->prefs;
	strlcpy(state->prefs.language, text, sizeof(state->prefs.language));
	(void)gui_i18n_set_locale(text);
	if (settings_save_prefs(state, &previous) < 0) {
		(void)gui_i18n_set_locale(previous.language);
		return -1;
	}
	return 0;
}

static int settings_set_cutout(struct script *script, script_value *args,
			       size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	int64_t x, y, width, height;
	shell_prefs previous;

	(void)count;
	(void)result;
	if (!state || !ipcbus_value_as_int(args[0].value, &x) ||
	    !ipcbus_value_as_int(args[1].value, &y) ||
	    !ipcbus_value_as_int(args[2].value, &width) ||
	    !ipcbus_value_as_int(args[3].value, &height) ||
	    width < 0 || height < 0 || width > SETTINGS_CUTOUT_SIZE_MAX ||
	    height > SETTINGS_CUTOUT_SIZE_MAX ||
	    x < INT32_MIN || x > INT32_MAX || y < INT32_MIN || y > INT32_MAX)
		return errno = EINVAL, -1;
	previous = state->prefs;
	state->prefs.cutout_x = x;
	state->prefs.cutout_y = y;
	state->prefs.cutout_w = width;
	state->prefs.cutout_h = height;
	return settings_save_prefs(state, &previous);
}

static int settings_set_pin(struct script *script, script_value *args,
			    size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *text;
	char pin[SETTINGS_PIN_MAX_LENGTH + 1U] = {0};
	shell_prefs previous;
	size_t length;

	(void)count;
	(void)result;
	text = ipcbus_value_as_string(args[0].value, NULL);
	if (!state || !text)
		return errno = EINVAL, -1;
	length = strlen(text);
	if (length < SETTINGS_PIN_MIN_LENGTH || length > SETTINGS_PIN_MAX_LENGTH)
		goto invalid;
	for (size_t i = 0; i < length; i++)
		if (text[i] < '0' || text[i] > '9')
			goto invalid;
	memcpy(pin, text, length + 1U);
	previous = state->prefs;
	if (settings_preferences_set_pin(&state->prefs, pin) < 0) {
		explicit_bzero(pin, sizeof(pin));
		state->prefs = previous;
		return -1;
	}
	explicit_bzero(pin, sizeof(pin));
	return settings_save_prefs(state, &previous);
invalid:
	explicit_bzero(pin, sizeof(pin));
	return errno = EINVAL, -1;
}

static int settings_clear_pin(struct script *script, script_value *args,
			      size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	shell_prefs previous;

	(void)args;
	(void)count;
	(void)result;
	if (!state || shell_prefs_remove_pin() < 0)
		return -1;
	previous = state->prefs;
	state->prefs.lock_pin_hash[0] = 0;
	return settings_save_prefs(state, &previous);
}

static int settings_shift_time_api(struct script *script, script_value *args,
				   size_t count, script_value *result)
{
	int64_t seconds;

	(void)script;
	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &seconds))
		return errno = EINVAL, -1;
	return settings_datetime_shift(seconds);
}

static int settings_set_timezone(struct script *script, script_value *args,
				 size_t count, script_value *result)
{
	int64_t minutes;

	(void)script;
	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &minutes) || minutes < -1440 || minutes > 1440)
		return errno = EINVAL, -1;
	return settings_datetime_set_zone(SETTINGS_DATETIME_TZ_PATH, minutes);
}

static int settings_wifi_scan_api(struct script *script, script_value *args,
				  size_t count, script_value *result)
{
	(void)script; (void)args; (void)count; (void)result;
	return settings_services_wifi_scan();
}

static int settings_wifi_disconnect_api(struct script *script, script_value *args,
				       size_t count, script_value *result)
{
	(void)script; (void)args; (void)count; (void)result;
	return settings_services_wifi_disconnect();
}

static int settings_wifi_connect_api(struct script *script, script_value *args,
				     size_t count, script_value *result)
{
	int64_t index;
	const char *password = NULL;
	char *copy = NULL;
	int rc;

	(void)script; (void)count; (void)result;
	if (!ipcbus_value_as_int(args[0].value, &index) || index < 0)
		return errno = EINVAL, -1;
	if (count >= 2 && args[1].value &&
	    ipcbus_value_type(args[1].value) == IPCBUS_TYPE_STRING) {
		password = ipcbus_value_as_string(args[1].value, NULL);
		if (password) {
			copy = strdup(password);
			if (!copy)
				return -1;
			password = copy;
		}
	}
	rc = settings_services_wifi_connect((size_t)index, password);
	if (copy) {
		explicit_bzero(copy, strlen(copy));
		free(copy);
	}
	return rc;
}

static int settings_governor_api(struct script *script, script_value *args,
				 size_t count, script_value *result)
{
	int64_t index;
	const char *governor;

	(void)script; (void)count; (void)result;
	if (!ipcbus_value_as_int(args[0].value, &index) || index < 0 ||
	    !(governor = ipcbus_value_as_string(args[1].value, NULL)))
		return errno = EINVAL, -1;
	return settings_services_set_governor((size_t)index, governor);
}

static int settings_log_level_api(struct script *script, script_value *args,
				  size_t count, script_value *result)
{
	bool console;
	int64_t level;

	(void)script; (void)count; (void)result;
	if (!ipcbus_value_as_bool(args[0].value, &console) ||
	    !ipcbus_value_as_int(args[1].value, &level))
		return errno = EINVAL, -1;
	return settings_services_set_level(console, level);
}

static int settings_boot_rescan_api(struct script *script, script_value *args,
				    size_t count, script_value *result)
{
	(void)script; (void)args; (void)count; (void)result;
	return settings_services_rescan_boot();
}

static int settings_dnd_api(struct script *script, script_value *args,
			    size_t count, script_value *result)
{
	bool enabled, critical;
	settings_services *services = settings_services_state();

	(void)script; (void)count; (void)result;
	if (!ipcbus_value_as_bool(args[0].value, &enabled) ||
	    !ipcbus_value_as_bool(args[1].value, &critical) || services->bus < 0)
		return errno = EINVAL, -1;
	return notification_client_set_dnd(services->bus, NOTIFICATION_BUS_PATH,
					  enabled, critical);
}

static int settings_channel_api(struct script *script, script_value *args,
				 size_t count, script_value *result)
{
	settings_services *services = settings_services_state();
	notification_channel channel;
	const char *app, *category;
	int64_t importance;
	bool bypass;

	(void)script; (void)count; (void)result;
	app = ipcbus_value_as_string(args[0].value, NULL);
	category = ipcbus_value_as_string(args[1].value, NULL);
	if (!app || !category || !ipcbus_value_as_int(args[2].value, &importance) ||
	    !ipcbus_value_as_bool(args[3].value, &bypass) || importance < 0 ||
	    importance > NOTIFICATION_IMPORTANCE_HIGH || services->bus < 0)
		return errno = EINVAL, -1;
	notification_channel_init(&channel);
	strlcpy(channel.app, app, sizeof(channel.app));
	strlcpy(channel.category, category, sizeof(channel.category));
	channel.importance = importance;
	channel.bypass_dnd = bypass;
	return notification_client_set_channel(services->bus, NOTIFICATION_BUS_PATH,
					       &channel);
}

static int settings_bluetooth_action_api(struct script *script, script_value *args,
					 size_t count, script_value *result)
{
	struct settings_state *state = script_call_data(script);
	const char *adapter, *method;
	ipcbus_value *copy = NULL;
	int rc;

	(void)count; (void)result;
	adapter = ipcbus_value_as_string(args[0].value, NULL);
	method = ipcbus_value_as_string(args[1].value, NULL);
	if (!state || !adapter || !method)
		return errno = EINVAL, -1;
	if (count >= 3 && args[2].value &&
	    ipcbus_value_type(args[2].value) != IPCBUS_TYPE_NULL) {
		copy = script_tree_clone(args[2].value);
		if (!copy)
			return -1;
	}
	rc = settings_bluetooth_call(&state->bluetooth, adapter, method, copy);
	ipcbus_value_free(copy);
	return rc;
}

static const script_api settings_apis[] = {
	{"settings.snapshot", "", 'v', settings_snapshot},
	{"settings.set_service_root", "s", '-', settings_set_service_root},
	{"settings.set_active", "b", '-', settings_set_active},
	{"settings.bus_event", "v", '-', settings_bus_event},
	{"settings.observe_input", "v", '-', settings_observe_input},
	{"settings.vibration.snapshot", "", 'v', settings_vibration_snapshot},
	{"settings.vibration.start", "", '-', settings_vibration_start},
	{"settings.vibration.single", "", '-', settings_vibration_single},
	{"settings.vibration.pattern", "", '-', settings_vibration_pattern},
	{"settings.vibration.set_intensity", "i", '-', settings_vibration_set_intensity_api},
	{"settings.set_theme", "s", '-', settings_set_theme},
	{"settings.set_nav", "s", '-', settings_set_nav},
	{"settings.set_mode", "s", '-', settings_set_mode},
	{"settings.set_wallpaper", "s", '-', settings_set_wallpaper},
	{"settings.set_int", "si", '-', settings_set_int_pref},
	{"settings.set_bool", "sb", '-', settings_set_bool_pref},
	{"settings.set_language", "s", '-', settings_set_language},
	{"settings.set_cutout", "iiii", '-', settings_set_cutout},
	{"settings.set_pin", "s", '-', settings_set_pin},
	{"settings.clear_pin", "", '-', settings_clear_pin},
	{"settings.shift_time", "i", '-', settings_shift_time_api},
	{"settings.set_timezone", "i", '-', settings_set_timezone},
	{"settings.wifi_scan", "", '-', settings_wifi_scan_api},
	{"settings.wifi_disconnect", "", '-', settings_wifi_disconnect_api},
	{"settings.wifi_connect", "iv?", '-', settings_wifi_connect_api},
	{"settings.set_governor", "is", '-', settings_governor_api},
	{"settings.set_log_level", "bi", '-', settings_log_level_api},
	{"settings.boot_rescan", "", '-', settings_boot_rescan_api},
	{"settings.set_dnd", "bb", '-', settings_dnd_api},
	{"settings.set_channel", "ssib", '-', settings_channel_api},
	{"settings.bluetooth_action", "ssv?", '-', settings_bluetooth_action_api},
};

static void settings_fini(void *opaque)
{
	struct settings_state *state = opaque;

	if (!state)
		return;
	settings_vibration_stop(state);
	settings_vibration_destroy();
	if (settings_vibration_state == state)
		settings_vibration_state = NULL;
	settings_bluetooth_close(&state->bluetooth);
	if (state->bus_watch && state->host && state->host->unwatch_fd)
		(void)state->host->unwatch_fd(state->host->ctx, state->bus_watch);
	settings_services_destroy();
	if (state->model_ready)
		settings_model_destroy(&state->model);
	explicit_bzero(&state->prefs, sizeof(state->prefs));
	explicit_bzero(state, sizeof(*state));
	free(state);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct settings_state *state;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	state = calloc(1, sizeof(*state));
	if (!state)
		return -1;
	state->bluetooth.bus = -1;
	state->host = host;
	state->vibration_host = host;
	settings_vibration_state = state;
	state->active = true;
	shell_prefs_init(&state->prefs);
	settings_vibration_init();
	settings_vibration_set_foreground_check(settings_vibration_foreground);
	settings_vibration_set_intensity_policy(settings_vibration_intensity_allowed, state);
	if (host->set_stop && host->set_stop(host->ctx, settings_vibration_stop, state) < 0) {
		settings_fini(state);
		return -1;
	}
	settings_services_init();
	settings_watch_bus(state);
	if (host->register_apis(host->ctx, settings_apis,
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
