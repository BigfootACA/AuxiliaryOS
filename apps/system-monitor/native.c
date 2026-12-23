/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.system-monitor. */

#include "system-monitor-private.h"
#include "drawing.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-material.h>
#include <ipcbus.h>
#include <script/script.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SYSMON_DIRECTORY_BUFFER 4096U

struct sysmon_dirent64 {
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
};

struct sysmon_state {
	system_monitor_model model;
	bool visible;
	uint8_t history[4][SYSTEM_MONITOR_HISTORY_POINTS];
	size_t history_count;
	lv_obj_t *charts[4];
	struct sysmon_chart_binding {
		struct sysmon_state *state;
		unsigned metric;
	} chart_bindings[4];
};

static int64_t map_int_value(const ipcbus_value *map, const char *key)
{
	int64_t value;

	return map && ipcbus_value_as_int(ipcbus_value_get(map, key), &value) ?
		value : 0;
}

static void sysmon_history_update(struct sysmon_state *st, ipcbus_value *map)
{
	const ipcbus_value *gpu, *devices, *network, *sensors;
	uint64_t gpu_total = 0, gpu_count = 0, max_temp = 0;
	int64_t network_total;

	uint8_t values[4];
	size_t next_count;
	values[0] = (uint8_t)(map_int_value(map, "cpu_percent") > 100 ? 100 :
		map_int_value(map, "cpu_percent"));
	gpu = ipcbus_value_get(map, "gpu");
	devices = gpu ? ipcbus_value_get(gpu, "devices") : NULL;
	if (devices && ipcbus_value_type(devices) == IPCBUS_TYPE_ARRAY)
		for (size_t index = 0; index < ipcbus_value_count(devices); index++) {
			const ipcbus_value *item = ipcbus_value_at(devices, index);
			int64_t busy = map_int_value(item, "busy_percent");

			if (busy >= 0) {
				gpu_total += (uint64_t)busy;
				gpu_count++;
			}
		}
	values[1] = (uint8_t)(gpu_count ? gpu_total / gpu_count : 0);
	network = ipcbus_value_get(map, "network");
	network_total = map_int_value(network, "rx_bytes") +
		map_int_value(network, "tx_bytes");
	values[2] = (uint8_t)(network_total > 0 ?
		(network_total > 1000000000LL ? 100 : network_total / 10000000LL) : 0);
	sensors = ipcbus_value_get(map, "sensors");
	if (sensors && ipcbus_value_type(sensors) == IPCBUS_TYPE_ARRAY)
		for (size_t index = 0; index < ipcbus_value_count(sensors); index++) {
			uint64_t temperature = (uint64_t)map_int_value(
				ipcbus_value_at(sensors, index), "temperature_mC");

			if (temperature > max_temp)
				max_temp = temperature;
		}
	values[3] = (uint8_t)(max_temp > 100000 ? 100 : max_temp / 1000);
	next_count = st->history_count;
	for (unsigned index = 0; index < 4; index++) {
		size_t count = st->history_count;

		system_monitor_history_append(st->history[index], &count, values[index]);
		if (index == 0)
			next_count = count;
	}
	st->history_count = next_count;
	for (unsigned index = 0; index < 4; index++)
		if (st->charts[index])
			lv_obj_invalidate(st->charts[index]);
}

static void sysmon_chart_draw(lv_event_t *event)
{
	struct sysmon_chart_binding *binding = lv_event_get_user_data(event);
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	lv_color_t color;

	if (!binding || !binding->state || binding->metric >= 4)
		return;
	switch (binding->metric) {
	case 0: color = scheme->primary; break;
	case 1: color = scheme->secondary; break;
	case 2: color = scheme->tertiary_container; break;
	default: color = scheme->error; break;
	}
	system_monitor_draw_history(lv_event_get_layer(event),
		lv_event_get_target(event), binding->state->history[binding->metric],
		binding->state->history_count, color);
}

static lv_obj_t *sysmon_chart_create(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct sysmon_chart_binding *binding = opaque;
	lv_obj_t *object;

	(void)tag;
	if (!binding || !(object = lv_obj_create(parent)))
		return NULL;
	lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(object, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_bg_opa(object, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(object, 0, 0);
	lv_obj_add_event_cb(object, sysmon_chart_draw, LV_EVENT_DRAW_POST, binding);
	binding->state->charts[binding->metric] = object;
	return object;
}

static bool read_text(const char *path, char *buffer, size_t size)
{
	FILE *file;

	if (!path || !buffer || size < 2 || !(file = fopen(path, "r")))
		return false;
	if (!fgets(buffer, (int)size, file)) {
		fclose(file);
		return false;
	}
	fclose(file);
	buffer[strcspn(buffer, "\r\n")] = '\0';
	return true;
}

static int set_string(ipcbus_value *map, const char *key, const char *value)
{
	ipcbus_value *item = ipcbus_value_string(value ? value : "");

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static int set_int(ipcbus_value *map, const char *key, int64_t value)
{
	ipcbus_value *item = ipcbus_value_int(value);

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static int set_bool(ipcbus_value *map, const char *key, bool value)
{
	ipcbus_value *item = ipcbus_value_bool(value);

	if (!item)
		return -1;
	return ipcbus_value_set(map, key, item);
}

static void collect_gpu(ipcbus_value *map)
{
	ipcbus_value *devices = ipcbus_value_array();
	char buffer[SYSMON_DIRECTORY_BUFFER];
	ssize_t length;
	int directory;

	if (!devices)
		return;
	directory = open("/sys/class/drm", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	while (directory >= 0 && (length = getdents64(directory, buffer,
			sizeof(buffer))) > 0) {
		for (size_t offset = 0; offset < (size_t)length;) {
			struct sysmon_dirent64 *entry = (void *)(buffer + offset);
			char path[256], value[64];
			ipcbus_value *item;
			long busy, current, maximum;
			size_t minimum = offsetof(struct sysmon_dirent64, name) + 1U;

			size_t record = entry->record_length;

			if (record < minimum || record > (size_t)length - offset)
				break;
			if (!memchr(entry->name, '\0', record -
				offsetof(struct sysmon_dirent64, name)) ||
				strncmp(entry->name, "card", 4) ||
				!isdigit((unsigned char)entry->name[4]))
			{
				offset += record;
				continue;
			}
			offset += record;
			item = ipcbus_value_map();
			if (!item)
				continue;
			snprintf(path, sizeof(path), "/sys/class/drm/%s/device/gpu_busy_percent",
				entry->name);
			busy = read_text(path, value, sizeof(value)) ? strtol(value, NULL, 10) : -1;
			snprintf(path, sizeof(path), "/sys/class/drm/%s/device/cur_freq",
				entry->name);
			current = read_text(path, value, sizeof(value)) ? strtol(value, NULL, 10) : -1;
			snprintf(path, sizeof(path), "/sys/class/drm/%s/device/max_freq",
				entry->name);
			maximum = read_text(path, value, sizeof(value)) ? strtol(value, NULL, 10) : -1;
			(void)set_string(item, "name", entry->name);
			(void)set_int(item, "busy_percent", busy);
			(void)set_int(item, "cur_freq", current);
			(void)set_int(item, "max_freq", maximum);
			if (ipcbus_value_append(devices, item) < 0)
				ipcbus_value_free(item);
		}
	}
	if (directory >= 0)
		close(directory);
	(void)ipcbus_value_set(map, "devices", devices);
}

static void collect_network(ipcbus_value *map)
{
	ipcbus_value *interfaces = ipcbus_value_array();
	FILE *file = fopen("/proc/net/dev", "r");
	char line[512];
	uint64_t rx_total = 0, tx_total = 0;

	if (!interfaces)
		return;
	if (file) {
		while (fgets(line, sizeof(line), file)) {
			char name[64], state_path[256], state[32];
			unsigned long long fields[9];
			ipcbus_value *item;

			if (sscanf(line, " %63[^:]: %llu %llu %llu %llu %llu %llu %llu %llu %llu",
				name, &fields[0], &fields[1], &fields[2], &fields[3],
				&fields[4], &fields[5], &fields[6], &fields[7], &fields[8]) != 9)
				continue;
			item = ipcbus_value_map();
			if (!item)
				continue;
			snprintf(state_path, sizeof(state_path), "/sys/class/net/%s/operstate", name);
			(void)set_string(item, "name", name);
			(void)set_int(item, "rx_bytes", (int64_t)fields[0]);
			(void)set_int(item, "tx_bytes", (int64_t)fields[8]);
			(void)set_string(item, "state",
				read_text(state_path, state, sizeof(state)) ? state : "unknown");
			if (UINT64_MAX - rx_total < fields[0])
				rx_total = UINT64_MAX;
			else
				rx_total += fields[0];
			if (UINT64_MAX - tx_total < fields[8])
				tx_total = UINT64_MAX;
			else
				tx_total += fields[8];
			if (ipcbus_value_append(interfaces, item) < 0)
				ipcbus_value_free(item);
		}
		fclose(file);
	}
	(void)ipcbus_value_set(map, "interfaces", interfaces);
	(void)set_int(map, "rx_bytes", (int64_t)rx_total);
	(void)set_int(map, "tx_bytes", (int64_t)tx_total);
}

static void collect_sensors(ipcbus_value *map)
{
	ipcbus_value *sensors = ipcbus_value_array();
	char buffer[SYSMON_DIRECTORY_BUFFER];
	ssize_t length;
	int directory;

	if (!sensors)
		return;
	directory = open("/sys/class/thermal", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	while (directory >= 0 && (length = getdents64(directory, buffer,
			sizeof(buffer))) > 0) {
		for (size_t offset = 0; offset < (size_t)length;) {
			struct sysmon_dirent64 *entry = (void *)(buffer + offset);
			char path[256], value[64], name[128];
			ipcbus_value *item;
			long temperature;
			size_t minimum = offsetof(struct sysmon_dirent64, name) + 1U;

			size_t record = entry->record_length;

			if (record < minimum || record > (size_t)length - offset)
				break;
			if (!memchr(entry->name, '\0', record -
				offsetof(struct sysmon_dirent64, name))) {
				offset += record;
				continue;
			}
			offset += record;
			if (strncmp(entry->name, "thermal_zone", 11))
				continue;
			snprintf(path, sizeof(path), "/sys/class/thermal/%s/temp", entry->name);
			if (!read_text(path, value, sizeof(value)))
				continue;
			temperature = strtol(value, NULL, 10);
			snprintf(path, sizeof(path), "/sys/class/thermal/%s/type", entry->name);
			if (!read_text(path, name, sizeof(name)))
				snprintf(name, sizeof(name), "%s", entry->name);
			item = ipcbus_value_map();
			if (!item)
				continue;
			(void)set_string(item, "name", name);
			(void)set_int(item, "temperature_mC", temperature);
			if (ipcbus_value_append(sensors, item) < 0)
				ipcbus_value_free(item);
		}
	}
	if (directory >= 0)
		close(directory);
	(void)ipcbus_value_set(map, "sensors", sensors);
}

static ipcbus_value *sysmon_snapshot_value(struct sysmon_state *st)
{
	const system_monitor_snapshot *snapshot = &st->model.snapshot;
	ipcbus_value *map = ipcbus_value_map();
	ipcbus_value *processes;
	ipcbus_value *gpu;
	ipcbus_value *network;
	uint64_t used;

	if (!map)
		return NULL;
	used = snapshot->memory_total_kib > snapshot->memory_available_kib ?
		snapshot->memory_total_kib - snapshot->memory_available_kib : 0;
	processes = ipcbus_value_array();
	if (!processes) {
		ipcbus_value_free(map);
		return NULL;
	}
	(void)set_int(map, "mem_total_kib", snapshot->memory_total_kib);
	(void)set_int(map, "mem_avail_kib", snapshot->memory_available_kib);
	(void)set_int(map, "mem_used_kib", used);
	(void)set_int(map, "uptime_s", snapshot->uptime_ms / 1000U);
	(void)set_int(map, "cpu_basis_points", st->model.cpu_basis_points);
	(void)set_int(map, "cpu_percent", st->model.cpu_basis_points / 100U);
	(void)set_int(map, "process_count", snapshot->process_count);
	(void)set_int(map, "runnable", snapshot->runnable);
	(void)set_int(map, "cpu_count", snapshot->cpu_count);
	(void)set_bool(map, "paused", st->model.paused);
	(void)set_string(map, "filter", system_monitor_model_filter_text(&st->model));
	(void)set_string(map, "error", st->model.error);
	for (unsigned index = 0; index < 3; index++) {
		char key[16];

		snprintf(key, sizeof(key), "load_%u_milli", index);
		(void)set_int(map, key, st->model.load_milli[index]);
	}
	for (size_t index = 0; index < st->model.view_count; index++) {
		const system_monitor_process *process =
			&snapshot->processes[st->model.view[index]];
		ipcbus_value *item = ipcbus_value_map();

		if (!item)
			continue;
		if (!process->command[0] && st->model.backend->command)
			st->model.backend->command(st->model.backend_opaque,
				(system_monitor_process *)process);
		(void)set_int(item, "pid", process->identity.pid);
		(void)set_int(item, "ppid", process->ppid);
		(void)set_string(item, "name", process->identity.name);
		(void)set_string(item, "command", process->command);
		(void)set_string(item, "state", (char[]){ process->state ? process->state : '?', 0 });
		(void)set_int(item, "rss_kib", process->rss_kib);
		(void)set_int(item, "cpu_basis_points", process->cpu_basis_points);
		(void)set_int(item, "memory_basis_points", process->memory_basis_points);
		(void)set_bool(item, "selected", index == st->model.selected_view);
		if (ipcbus_value_append(processes, item) < 0)
			ipcbus_value_free(item);
	}
	(void)ipcbus_value_set(map, "procs", processes);
	gpu = ipcbus_value_map();
	network = ipcbus_value_map();
	if (gpu) {
		collect_gpu(gpu);
		(void)ipcbus_value_set(map, "gpu", gpu);
	}
	if (network) {
		collect_network(network);
		(void)ipcbus_value_set(map, "network", network);
	}
	collect_sensors(map);
	sysmon_history_update(st, map);
	return map;
}

static int sysmon_snapshot(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);

	(void)args;
	(void)count;
	if (!st) {
		errno = EINVAL;
		return -1;
	}
	if (st->visible)
		(void)system_monitor_model_refresh(&st->model, true);
	result->value = sysmon_snapshot_value(st);
	return result->value ? 0 : -1;
}

static int sysmon_refresh(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	(void)args;
	(void)count;
	return sysmon_snapshot(s, NULL, 0, result);
}

static int sysmon_set_visible(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	bool visible;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_bool(args[0].value, &visible)) {
		errno = EINVAL;
		return -1;
	}
	st->visible = visible;
	return 0;
}

static int sysmon_set_filter(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	const char *filter;

	(void)count;
	(void)result;
	filter = ipcbus_value_as_string(args[0].value, NULL);
	if (!st || !filter) {
		errno = EINVAL;
		return -1;
	}
	return system_monitor_model_set_filter(&st->model, filter);
}

static int sysmon_set_sort(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	int64_t sort;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &sort) || sort < 0 ||
		sort > SYSTEM_MONITOR_SORT_NAME) {
		errno = EINVAL;
		return -1;
	}
	return system_monitor_model_set_sort(&st->model, (system_monitor_sort)sort);
}

static int sysmon_select(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	int64_t index;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &index) || index < 0) {
		errno = EINVAL;
		return -1;
	}
	return system_monitor_model_select(&st->model, (size_t)index);
}

static int sysmon_move(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	int64_t rows;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &rows)) {
		errno = EINVAL;
		return -1;
	}
	return system_monitor_model_move_selection(&st->model, rows);
}

static int sysmon_pause(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);

	(void)args;
	(void)count;
	(void)result;
	return st ? system_monitor_model_toggle_pause(&st->model) : (errno = EINVAL, -1);
}

static int sysmon_request_signal(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	int64_t signal;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &signal) ||
		(signal != SIGTERM && signal != SIGKILL)) {
		errno = EINVAL;
		return -1;
	}
	if (st->model.selected_view == SYSTEM_MONITOR_NO_INDEX ||
		st->model.selected_view >= st->model.view_count) {
		errno = ENOENT;
		return -1;
	}
	return system_monitor_model_request_signal(&st->model,
		signal == SIGKILL ? SYSTEM_MONITOR_CONFIRM_KILL :
		SYSTEM_MONITOR_CONFIRM_TERM);
}

static int sysmon_confirm_signal(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);

	(void)args;
	(void)count;
	(void)result;
	return st ? system_monitor_model_confirm_signal(&st->model) : (errno = EINVAL, -1);
}

static int sysmon_cancel_signal(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);

	(void)args;
	(void)count;
	(void)result;
	return st ? system_monitor_model_cancel_signal(&st->model) : (errno = EINVAL, -1);
}

static const script_api sysmon_apis[] = {
	{"sysmon.snapshot", "", 'v', sysmon_snapshot},
	{"sysmon.refresh", "", 'v', sysmon_refresh},
	{"sysmon.visible", "b", '-', sysmon_set_visible},
	{"sysmon.filter", "s", '-', sysmon_set_filter},
	{"sysmon.sort", "i", '-', sysmon_set_sort},
	{"sysmon.select", "i", '-', sysmon_select},
	{"sysmon.move", "i", '-', sysmon_move},
	{"sysmon.pause", "", '-', sysmon_pause},
	{"sysmon.request_signal", "i", '-', sysmon_request_signal},
	{"sysmon.confirm_signal", "", '-', sysmon_confirm_signal},
	{"sysmon.cancel_signal", "", '-', sysmon_cancel_signal},
};

static void sysmon_fini(void *opaque)
{
	struct sysmon_state *st = opaque;

	if (!st)
		return;
	system_monitor_model_destroy(&st->model);
	free(st);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct sysmon_state *st;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
		!host->register_apis || !host->register_widget) {
		errno = EINVAL;
		return -1;
	}
	st = calloc(1, sizeof(*st));
	if (!st) {
		errno = ENOMEM;
		return -1;
	}
	if (system_monitor_model_init(&st->model, &system_monitor_proc_backend,
		NULL, SYSTEM_MONITOR_DEFAULT_INTERVAL_MS) < 0) {
		free(st);
		return -1;
	}
	st->visible = true;
	for (unsigned index = 0; index < 4; index++) {
		st->chart_bindings[index].state = st;
		st->chart_bindings[index].metric = index;
	}
	(void)system_monitor_model_refresh(&st->model, true);
	if (host->register_widget(host->ctx, "aux_sysmon_cpu_chart",
		 sysmon_chart_create, &st->chart_bindings[0]) < 0 ||
		host->register_widget(host->ctx, "aux_sysmon_gpu_chart",
		 sysmon_chart_create, &st->chart_bindings[1]) < 0 ||
		host->register_widget(host->ctx, "aux_sysmon_network_chart",
		 sysmon_chart_create, &st->chart_bindings[2]) < 0 ||
		host->register_widget(host->ctx, "aux_sysmon_sensor_chart",
		 sysmon_chart_create, &st->chart_bindings[3]) < 0 ||
		host->register_apis(host->ctx, sysmon_apis,
			sizeof(sysmon_apis) / sizeof(*sysmon_apis), st) < 0) {
		system_monitor_model_destroy(&st->model);
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = sysmon_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
