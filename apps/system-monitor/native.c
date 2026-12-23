/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.system-monitor. */

#include "system-monitor-private.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/i18n.h>
#include <gui/lvgl-material.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Samples the CPU chart keeps: a minute at the default interval. */
#define SYSMON_HISTORY_POINTS 60U

struct sysmon_state {
	system_monitor_model model;
	lv_obj_t *chart;
	lv_chart_series_t *series;
	uint64_t drawn_generation;
	uint8_t history[SYSMON_HISTORY_POINTS];
	unsigned history_count;
};

static void sysmon_chart_update(struct sysmon_state *st, bool flush)
{
	unsigned offset;
	int32_t *points;

	if (st->model.refresh_generation != st->drawn_generation) {
		uint32_t basis = st->model.cpu_basis_points;
		uint8_t percent = (uint8_t)(basis > 10000U ? 100U : basis / 100U);

		st->drawn_generation = st->model.refresh_generation;
		if (st->history_count < SYSMON_HISTORY_POINTS) {
			st->history[st->history_count++] = percent;
		} else {
			memmove(st->history, st->history + 1, SYSMON_HISTORY_POINTS - 1U);
			st->history[SYSMON_HISTORY_POINTS - 1U] = percent;
		}
	}
	if (!st->chart)
		return;
	offset = SYSMON_HISTORY_POINTS - st->history_count;
	points = lv_chart_get_y_array(st->chart, st->series);
	for (unsigned index = 0; index < SYSMON_HISTORY_POINTS; index++)
		points[index] = index < offset ? LV_CHART_POINT_NONE :
			st->history[index - offset];
	/* A redraw every sample would be most of what this program costs. */
	if (flush || st->model.refresh_generation <= 1U ||
		st->model.refresh_generation % 5U == 0U)
		lv_chart_refresh(st->chart);
}

static void sysmon_chart_deleted(lv_event_t *event)
{
	struct sysmon_state *st = lv_event_get_user_data(event);

	st->chart = NULL;
}

static lv_obj_t *sysmon_chart_create(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct sysmon_state *st = opaque;
	lv_obj_t *chart;

	(void)tag;
	if (st->chart || !(chart = lv_chart_create(parent)))
		return NULL;
	lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
	lv_chart_set_point_count(chart, SYSMON_HISTORY_POINTS);
	lv_chart_set_range(chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
	lv_chart_set_div_line_count(chart, 0, 0);
	/* Room for the line's width at 0% and 100%. */
	lv_obj_set_style_pad_ver(chart, aux_m3_dp(2), 0);
	lv_obj_set_style_pad_hor(chart, 0, 0);
	lv_obj_set_style_line_width(chart, aux_m3_dp(2), LV_PART_ITEMS);
	lv_obj_set_style_width(chart, 0, LV_PART_INDICATOR);
	lv_obj_set_style_height(chart, 0, LV_PART_INDICATOR);
	lv_obj_remove_flag(chart, LV_OBJ_FLAG_CLICKABLE);
	st->series = lv_chart_add_series(chart, aux_m3_scheme_current()->primary,
		LV_CHART_AXIS_PRIMARY_Y);
	lv_obj_add_event_cb(chart, sysmon_chart_deleted, LV_EVENT_DELETE, st);
	st->chart = chart;
	sysmon_chart_update(st, true);
	return chart;
}

static int set_string(ipcbus_value *map, const char *key, const char *value)
{
	ipcbus_value *item = ipcbus_value_string(value ? value : "");

	/* A process may name itself in bytes that are not UTF-8. */
	if (!item && value) {
		char *copy = strdup(value);

		if (!copy)
			return -1;
		for (char *at = copy; *at; at++)
			if ((unsigned char)*at >= 0x80)
				*at = '?';
		item = ipcbus_value_string(copy);
		free(copy);
	}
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

/* Sample when due; explicit is the Refresh button, which also works paused. */
static int sysmon_sample(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	bool explicit_refresh;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_bool(args[0].value, &explicit_refresh))
		return errno = EINVAL, -1;
	/* A failed snapshot is in the model's error, which the view shows. */
	(void)system_monitor_model_refresh(&st->model, explicit_refresh);
	sysmon_chart_update(st, explicit_refresh);
	return 0;
}

/*
 * The script translates the model's messages, which are msgids. One carries a
 * reason, so it is translated here.
 */
static int sysmon_set_error(ipcbus_value *map, const char *error)
{
	static const char prefix[] = "snapshot failed: ";
	char text[SYSTEM_MONITOR_ERROR_MAX * 2];

	if (!strncmp(error, prefix, sizeof(prefix) - 1)) {
		snprintf(text, sizeof(text), _("snapshot failed: %s"),
			error + sizeof(prefix) - 1);
		error = text;
	}
	return set_string(map, "error", error);
}

static int sysmon_read(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	system_monitor_model *model;
	const system_monitor_snapshot *snapshot;
	const system_monitor_process *process;
	ipcbus_value *map;
	int error = 0;

	(void)args;
	(void)count;
	if (!st)
		return errno = EINVAL, -1;
	model = &st->model;
	snapshot = &model->snapshot;
	map = ipcbus_value_map();
	if (!map)
		return errno = ENOMEM, -1;
	error |= set_int(map, "valid", model->valid);
	error |= set_int(map, "cpu_basis_points", model->cpu_basis_points);
	error |= set_int(map, "mem_total_kib", snapshot->memory_total_kib);
	error |= set_int(map, "mem_avail_kib", snapshot->memory_available_kib);
	error |= set_int(map, "load_valid", snapshot->load_valid);
	error |= set_int(map, "load_1", model->load_milli[0]);
	error |= set_int(map, "load_5", model->load_milli[1]);
	error |= set_int(map, "load_15", model->load_milli[2]);
	error |= set_int(map, "uptime_s", snapshot->uptime_ms / 1000U);
	error |= set_int(map, "process_count", snapshot->process_count);
	error |= set_int(map, "runnable", snapshot->runnable);
	error |= set_int(map, "cpu_count", snapshot->cpu_count);
	error |= set_int(map, "rows", model->view_count);
	error |= set_int(map, "paused", model->paused);
	error |= set_int(map, "sort", model->sort);
	error |= set_int(map, "ascending", model->ascending);
	error |= set_int(map, "confirmation", model->confirmation);
	error |= set_int(map, "confirm_pid", model->confirmation_identity.pid);
	error |= set_string(map, "confirm_name", model->confirmation_identity.name);
	error |= sysmon_set_error(map, model->error);
	process = system_monitor_model_selected(model);
	error |= set_int(map, "selected",
		process ? (int64_t)model->selected_view : -1);
	if (process) {
		error |= set_int(map, "pid", process->identity.pid);
		error |= set_int(map, "start",
			(int64_t)process->identity.start_ticks);
		error |= set_string(map, "name", process->identity.name);
		error |= set_string(map, "command",
			system_monitor_model_selected_command(model));
	}
	if (error) {
		ipcbus_value_free(map);
		return errno = ENOMEM, -1;
	}
	result->value = map;
	return 0;
}

static int sysmon_row(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	const system_monitor_process *process;
	ipcbus_value *map;
	char state[2];
	int64_t index;
	int error = 0;

	(void)count;
	if (!st || !ipcbus_value_as_int(args[0].value, &index) || index < 0 ||
		(uint64_t)index >= st->model.view_count)
		return errno = EINVAL, -1;
	process = &st->model.snapshot.processes[st->model.view[index]];
	map = ipcbus_value_map();
	if (!map)
		return errno = ENOMEM, -1;
	state[0] = process->state ? process->state : '?';
	state[1] = '\0';
	error |= set_int(map, "pid", process->identity.pid);
	error |= set_int(map, "start", (int64_t)process->identity.start_ticks);
	error |= set_string(map, "name", process->identity.name);
	error |= set_int(map, "cpu_basis_points", process->cpu_basis_points);
	error |= set_int(map, "rss_kib", process->rss_kib);
	error |= set_string(map, "state", state);
	error |= set_int(map, "selected",
		(size_t)index == st->model.selected_view);
	if (error) {
		ipcbus_value_free(map);
		return errno = ENOMEM, -1;
	}
	result->value = map;
	return 0;
}

static int sysmon_filter(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	const char *filter = ipcbus_value_as_string(args[0].value, NULL);

	(void)count;
	(void)result;
	if (!st || !filter)
		return errno = EINVAL, -1;
	return system_monitor_model_set_filter(&st->model, filter) < 0 ? -1 : 0;
}

static int sysmon_sort(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	int64_t sort;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &sort) || sort < 0 ||
		sort > SYSTEM_MONITOR_SORT_NAME)
		return errno = EINVAL, -1;
	return system_monitor_model_set_sort(&st->model,
		(system_monitor_sort)sort) < 0 ? -1 : 0;
}

/* Selects a process by what stays its own while the rows move. */
static bool sysmon_choose(struct sysmon_state *st, int64_t pid, int64_t start)
{
	for (size_t index = 0; index < st->model.view_count; index++) {
		const system_monitor_identity *identity =
			&st->model.snapshot.processes[st->model.view[index]].identity;

		if (identity->pid == pid && (int64_t)identity->start_ticks == start)
			return system_monitor_model_select(&st->model, index) >= 0;
	}
	return false;
}

static int sysmon_select(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	int64_t pid, start;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &pid) ||
		!ipcbus_value_as_int(args[1].value, &start))
		return errno = EINVAL, -1;
	/* One that has gone leaves the selection as it was. */
	(void)sysmon_choose(st, pid, start);
	return 0;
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
	if (!st || !ipcbus_value_as_int(args[0].value, &rows))
		return errno = EINVAL, -1;
	return system_monitor_model_move_selection(&st->model, rows) < 0 ? -1 : 0;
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
	if (!st)
		return errno = EINVAL, -1;
	return system_monitor_model_toggle_pause(&st->model) < 0 ? -1 : 0;
}

/*
 * Ask about the process the view names; a protected or vanished one leaves the
 * model's error.
 */
static int sysmon_signal(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	int64_t pid, start;
	bool force;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_bool(args[0].value, &force) ||
		!ipcbus_value_as_int(args[1].value, &pid) ||
		!ipcbus_value_as_int(args[2].value, &start))
		return errno = EINVAL, -1;
	if (!sysmon_choose(st, pid, start)) {
		snprintf(st->model.error, sizeof(st->model.error), "%s",
			N_("Process changed; signal cancelled"));
		return 0;
	}
	(void)system_monitor_model_request_signal(&st->model,
		force ? SYSTEM_MONITOR_CONFIRM_KILL : SYSTEM_MONITOR_CONFIRM_TERM);
	return 0;
}

/* Returns why the signal was not sent, or an empty string. */
static int sysmon_confirm(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);
	char text[SYSTEM_MONITOR_ERROR_MAX] = "";

	(void)args;
	(void)count;
	if (!st)
		return errno = EINVAL, -1;
	if (system_monitor_model_confirm_signal(&st->model) < 0) {
		if (errno == EPERM)
			snprintf(text, sizeof(text), "%s",
				_("Not permitted: the process belongs to another application or user"));
		else if (st->model.error[0])
			snprintf(text, sizeof(text), "%s", _(st->model.error));
		else {
			const char *reason = strerror(errno);

			snprintf(text, sizeof(text), "%s: %s",
				_("Cannot send the signal"), reason);
		}
	}
	result->value = ipcbus_value_string(text);
	return result->value ? 0 : (errno = ENOMEM, -1);
}

static int sysmon_cancel(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);

	(void)args;
	(void)count;
	(void)result;
	if (!st)
		return errno = EINVAL, -1;
	return system_monitor_model_cancel_signal(&st->model) < 0 ? -1 : 0;
}

static int sysmon_dismiss(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct sysmon_state *st = script_call_data(s);

	(void)args;
	(void)count;
	(void)result;
	if (!st)
		return errno = EINVAL, -1;
	st->model.error[0] = '\0';
	return 0;
}

static const script_api sysmon_apis[] = {
	{"sysmon.sample", "b", '-', sysmon_sample},
	{"sysmon.read", "", 'v', sysmon_read},
	{"sysmon.row", "i", 'v', sysmon_row},
	{"sysmon.filter", "s", '-', sysmon_filter},
	{"sysmon.sort", "i", '-', sysmon_sort},
	{"sysmon.select", "ii", '-', sysmon_select},
	{"sysmon.move", "i", '-', sysmon_move},
	{"sysmon.pause", "", '-', sysmon_pause},
	{"sysmon.signal", "bii", '-', sysmon_signal},
	{"sysmon.confirm", "", 'v', sysmon_confirm},
	{"sysmon.cancel", "", '-', sysmon_cancel},
	{"sysmon.dismiss", "", '-', sysmon_dismiss},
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
	(void)system_monitor_model_refresh(&st->model, true);
	if (host->register_widget(host->ctx, "aux_sysmon_cpu_chart",
			sysmon_chart_create, st) < 0 ||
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
