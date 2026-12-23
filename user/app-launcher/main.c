/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/app-launcher.h>
#include <gui/app-registry.h>
#include <gui/i18n.h>
#include <gui/image.h>
#include <gui/image-client.h>
#include <gui/lvgl-app-host.h>
#include <gui/lvgl-material.h>
#include <gui/shell-prefs.h>
#include <gui/wm-client.h>
#include <errno.h>
#include <getopt.h>
#include <libintl.h>
#include <linux/input-event-codes.h>
#include <lvgl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct open_state open_state;

struct open_icon_map {
	gui_image_view shared;
	void *pixels;
	size_t bytes;
	lv_image_dsc_t dsc;
	bool from_imaged;
	bool valid;
};

struct open_state {
	gui_app_registry registry;
	gui_app_launcher_file_info info;
	const char *path;
	const char *media_type;
	lv_obj_t *rows[GUI_APP_REGISTRY_LIMIT];
	lv_obj_t *indicators[GUI_APP_REGISTRY_LIMIT];
	struct open_icon_map icons[GUI_APP_REGISTRY_LIMIT];
	size_t capable[GUI_APP_REGISTRY_LIMIT];
	size_t capable_count;
	size_t selected;
	unsigned output;
	char selected_id[GUI_APP_REGISTRY_ID_MAX];
	int error;
	bool always_use;
	bool accepted;
};

static void open_usage(const char *name)
{
	printf(
		"Usage: %s [OPTION]... FILE\n"
		"Open FILE with its per-user MIME default or choose an application.\n\n"
		"  -d, --display=INDEX  pass output INDEX to graphical handlers\n"
		"  -c, --choose         choose an app even when a default exists\n"
		"  -h, --help           display this help and exit\n\n"
		"Options may appear before or after FILE. Use -- before a FILE beginning with -.\n",
		name
	);
}

static int open_parse_unsigned(const char *text, unsigned maximum, unsigned *result)
{
	char *end;
	unsigned long value;

	if (!text || !text[0] || text[0] == '-')
		return -1;
	errno = 0;
	value = strtoul(text, &end, 10);
	if (errno || end == text || *end || value > maximum)
		return -1;
	*result = (unsigned)value;
	return 0;
}

static int open_capable_apps(open_state *state)
{
	for (size_t index = 0; index < state->registry.count; index++) {
		if (gui_app_registry_handles(&state->registry.items[index], state->media_type)) {
			if (state->capable_count == GUI_APP_REGISTRY_LIMIT) {
				errno = E2BIG;
				return -1;
			}
			state->capable[state->capable_count++] = index;
		}
	}
	if (!state->capable_count) {
		errno = EOPNOTSUPP;
		return -1;
	}
	return 0;
}

static void open_release_icons(open_state *state)
{
	if (!state)
		return;
	for (size_t i = 0; i < GUI_APP_REGISTRY_LIMIT; i++) {
		if (state->icons[i].from_imaged)
			gui_image_client_detach(&state->icons[i].shared);
		else if (state->icons[i].pixels)
			(void)munmap(state->icons[i].pixels, state->icons[i].bytes);
		memset(&state->icons[i], 0, sizeof(state->icons[i]));
	}
}

static const lv_image_dsc_t *open_load_app_icon(
	open_state *state, size_t row_index, const gui_app_registry_entry *app, uint32_t size
)
{
	char wm_path[GUI_WINDOW_PATH_MAX];
	struct wm_icon_info info;
	gui_image_view shared = {0};
	const char *icon_name;
	void *pixels = NULL;
	bool from_imaged = false;
	int fd = -1;

	if (!state || !app || row_index >= GUI_APP_REGISTRY_LIMIT || !size)
		return NULL;
	if (state->icons[row_index].valid)
		return &state->icons[row_index].dsc;
	icon_name = (app->icon && app->icon[0]) ? app->icon :
		gui_icon_name_for_program(app->program);
	if (!icon_name || !icon_name[0])
		return NULL;
	if (gui_image_client_attach(NULL, IMAGED_REQUEST_ICON, icon_name, size, &shared) == 0 &&
	    shared.pixels && shared.width && shared.height && shared.stride &&
	    shared.bytes && shared.bytes <= UINT32_MAX) {
		pixels = (void *)shared.pixels;
		info = (struct wm_icon_info){
			.width = shared.width,
			.height = shared.height,
			.stride = (uint32_t)shared.stride,
			.format = WM_ICON_FORMAT_ARGB8888,
			.bytes = shared.bytes,
		};
		from_imaged = true;
	} else {
		if (shared.pixels)
			gui_image_client_detach(&shared);
		if (gui_wm_client_path(state->output, wm_path, sizeof(wm_path)) < 0)
			return NULL;
		if (gui_wm_client_icon(wm_path, icon_name, size, &info, &fd) < 0)
			return NULL;
		if (fd < 0 || !info.bytes || !info.width || !info.height || !info.stride ||
		    info.bytes > UINT32_MAX) {
			if (fd >= 0)
				close(fd);
			return NULL;
		}
		pixels = mmap(NULL, (size_t)info.bytes, PROT_READ, MAP_SHARED, fd, 0);
		close(fd);
		if (pixels == MAP_FAILED)
			return NULL;
	}
	state->icons[row_index].shared = shared;
	state->icons[row_index].from_imaged = from_imaged;
	state->icons[row_index].pixels = pixels;
	state->icons[row_index].bytes = (size_t)info.bytes;
	state->icons[row_index].dsc = (lv_image_dsc_t){
		.header = {
			.magic = LV_IMAGE_HEADER_MAGIC,
			.cf = LV_COLOR_FORMAT_ARGB8888,
			.w = info.width,
			.h = info.height,
			.stride = info.stride,
		},
		.data_size = (uint32_t)info.bytes,
		.data = pixels,
	};
	state->icons[row_index].valid = true;
	return &state->icons[row_index].dsc;
}

static void open_update_rows(open_state *state)
{
	const aux_m3_scheme *scheme = aux_m3_scheme_current();

	for (size_t index = 0; index < state->capable_count; index++) {
		bool active = index == state->selected;

		if (state->indicators[index])
			lv_label_set_text(state->indicators[index], active ? LV_SYMBOL_OK : "");
		if (state->rows[index] && scheme) {
			lv_obj_set_style_bg_color(
				state->rows[index],
				active ? scheme->secondary_container : scheme->surface_container, 0
			);
			lv_obj_set_style_bg_opa(
				state->rows[index], active ? LV_OPA_COVER : LV_OPA_TRANSP, 0
			);
			lv_obj_set_style_text_color(
				state->rows[index],
				active ? scheme->on_secondary_container : scheme->on_surface, 0
			);
		}
	}
}

static void open_row_clicked(lv_event_t *event)
{
	size_t index = (size_t)(uintptr_t)lv_event_get_user_data(event);
	open_state *state = lv_obj_get_user_data(lv_event_get_current_target(event));

	if (!state || index >= state->capable_count)
		return;
	state->selected = index;
	open_update_rows(state);
}

static void open_always_changed(lv_event_t *event)
{
	open_state *state = lv_event_get_user_data(event);

	state->always_use = lv_obj_has_state(lv_event_get_current_target(event), LV_STATE_CHECKED);
}

static void open_cancel_clicked(lv_event_t *event)
{
	open_state *state = lv_event_get_user_data(event);

	if (lv_event_get_target(event) != lv_event_get_current_target(event))
		return;
	if (state)
		state->accepted = false;
	aux_lv_app_request_quit();
}

static void open_cancel_button(lv_event_t *event)
{
	open_state *state = lv_event_get_user_data(event);

	if (state)
		state->accepted = false;
	aux_lv_app_request_quit();
}

static void open_accept_button(lv_event_t *event)
{
	open_state *state = lv_event_get_user_data(event);

	if (!state || state->selected >= state->capable_count)
		return;
	const gui_app_registry_entry *app =
		&state->registry.items[state->capable[state->selected]];

	strlcpy(state->selected_id, app->id, sizeof(state->selected_id));
	state->accepted = true;
	aux_lv_app_request_quit();
}

static enum aux_lv_app_back_result open_back(void *opaque)
{
	open_state *state = opaque;

	if (state)
		state->accepted = false;
	return AUX_LV_APP_BACK_QUIT;
}

static int open_event(const struct window_event *event, void *opaque)
{
	open_state *state = opaque;

	if (!event)
		return AUX_LV_APP_EVENT_NONE;
	if (event->type == WINDOW_EVENT_KEYBOARD_KEY && event->input.input_value == 1 &&
	    (event->input.input_code == KEY_ESC || event->input.input_code == KEY_BACK)) {
		if (state)
			state->accepted = false;
		return AUX_LV_APP_EVENT_QUIT;
	}
	return AUX_LV_APP_EVENT_NONE;
}

static void open_build(lv_obj_t *screen, void *opaque)
{
	open_state *state = opaque;
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	lv_display_t *display = lv_obj_get_display(screen);
	lv_obj_t *scrim, *panel, *title, *subtitle, *list, *checkbox, *footer;
	lv_obj_t *cancel_btn, *open_btn;
	int32_t disp_w, disp_h, panel_w, list_max_h, icon_px;
	size_t visible_rows;

	if (display) {
		lv_obj_set_style_bg_opa(lv_display_get_layer_bottom(display), LV_OPA_TRANSP, 0);
		disp_w = lv_display_get_horizontal_resolution(display);
		disp_h = lv_display_get_vertical_resolution(display);
	} else {
		disp_w = aux_m3_dp(560);
		disp_h = aux_m3_dp(640);
	}
	lv_obj_set_style_bg_opa(screen, LV_OPA_TRANSP, 0);
	lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

	scrim = lv_obj_create(screen);
	lv_obj_remove_style_all(scrim);
	lv_obj_set_size(scrim, LV_PCT(100), LV_PCT(100));
	lv_obj_set_style_bg_color(scrim, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(scrim, LV_OPA_50, 0);
	lv_obj_add_flag(scrim, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(scrim, open_cancel_clicked, LV_EVENT_CLICKED, state);

	panel = aux_m3_card(screen, AUX_M3_CARD_ELEVATED);
	panel_w = aux_m3_dp(420);
	if (disp_w > aux_m3_dp(32) && panel_w > disp_w - aux_m3_dp(32))
		panel_w = disp_w - aux_m3_dp(32);
	lv_obj_set_width(panel, panel_w);
	lv_obj_set_height(panel, LV_SIZE_CONTENT);
	lv_obj_set_style_max_height(panel, disp_h > aux_m3_dp(48) ? disp_h - aux_m3_dp(48) : disp_h, 0);
	lv_obj_set_style_radius(panel, aux_m3_dp(24), 0);
	lv_obj_set_style_pad_all(panel, aux_m3_dp(20), 0);
	lv_obj_set_style_pad_row(panel, aux_m3_dp(12), 0);
	lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_center(panel);

	title = aux_m3_text(panel, AUX_M3_TEXT_TITLE, dgettext("app-launcher", "Open with"));
	lv_obj_set_width(title, LV_PCT(100));

	subtitle = aux_m3_text(panel, AUX_M3_TEXT_BODY_SMALL, state->path ? state->path : "");
	aux_m3_text_set_variant(subtitle);
	lv_label_set_long_mode(subtitle, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(subtitle, LV_PCT(100));

	visible_rows = state->capable_count < 5U ? state->capable_count : 5U;
	list_max_h = aux_m3_dp((int32_t)(visible_rows * 58U + 8U));
	if (disp_h > 0 && list_max_h > disp_h * 45 / 100)
		list_max_h = disp_h * 45 / 100;
	list = lv_obj_create(panel);
	lv_obj_remove_style_all(list);
	lv_obj_set_size(list, LV_PCT(100), list_max_h);
	lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(list, aux_m3_dp(6), 0);
	lv_obj_set_scroll_dir(list, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);

	icon_px = aux_m3_dp(36);
	for (size_t index = 0; index < state->capable_count; index++) {
		const gui_app_registry_entry *app =
			&state->registry.items[state->capable[index]];
		const char *app_title = gui_app_registry_entry_title(app, gui_i18n_get_locale());
		const lv_image_dsc_t *icon = open_load_app_icon(state, index, app, (uint32_t)icon_px);
		lv_obj_t *row = lv_button_create(list);
		lv_obj_t *label, *indicator;

		if (!row)
			continue;
		state->rows[index] = row;
		lv_obj_set_size(row, LV_PCT(100), aux_m3_dp(54));
		lv_obj_set_style_radius(row, aux_m3_dp(14), 0);
		lv_obj_set_style_border_width(row, 0, 0);
		lv_obj_set_style_shadow_width(row, 0, 0);
		lv_obj_set_style_pad_hor(row, aux_m3_dp(12), 0);
		lv_obj_set_style_pad_ver(row, aux_m3_dp(6), 0);
		lv_obj_set_style_pad_column(row, aux_m3_dp(12), 0);
		lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(
			row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER
		);
		if (icon) {
			lv_obj_t *img = lv_image_create(row);

			lv_image_set_src(img, icon);
			lv_obj_set_size(img, icon_px, icon_px);
			lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CENTER);
			lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
		} else {
			lv_obj_t *badge = lv_obj_create(row);
			lv_obj_t *glyph = lv_label_create(badge);
			char initial[2] = { app_title && app_title[0] ? app_title[0] : '?', 0 };

			lv_obj_remove_style_all(badge);
			lv_obj_set_size(badge, icon_px, icon_px);
			lv_obj_set_style_radius(badge, aux_m3_dp(10), 0);
			if (scheme) {
				lv_obj_set_style_bg_color(badge, scheme->primary_container, 0);
				lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
				lv_obj_set_style_text_color(glyph, scheme->on_primary_container, 0);
			}
			lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
			lv_label_set_text(glyph, initial);
			lv_obj_center(glyph);
		}
		label = lv_label_create(row);
		lv_label_set_text(label, app_title ? app_title : app->id);
		lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
		lv_obj_set_width(label, 0);
		lv_obj_set_flex_grow(label, 1);
		lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
		indicator = lv_label_create(row);
		lv_label_set_text(indicator, "");
		lv_obj_remove_flag(indicator, LV_OBJ_FLAG_CLICKABLE);
		state->indicators[index] = indicator;
		lv_obj_add_event_cb(row, open_row_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)index);
		lv_obj_set_user_data(row, state);
	}

	checkbox = lv_checkbox_create(panel);
	lv_checkbox_set_text(checkbox, dgettext("app-launcher", "Always use this app"));
	lv_obj_set_height(checkbox, aux_m3_dp(44));
	lv_obj_add_event_cb(checkbox, open_always_changed, LV_EVENT_VALUE_CHANGED, state);

	footer = lv_obj_create(panel);
	lv_obj_remove_style_all(footer);
	lv_obj_set_size(footer, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_flex_align(footer, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(footer, aux_m3_dp(8), 0);
	lv_obj_set_style_pad_row(footer, aux_m3_dp(8), 0);

	cancel_btn = aux_m3_button(footer, AUX_M3_BUTTON_TEXT, NULL,
				   dgettext("app-launcher", "Cancel"));
	lv_obj_add_event_cb(cancel_btn, open_cancel_button, LV_EVENT_CLICKED, state);

	open_btn = aux_m3_button(footer, AUX_M3_BUTTON_FILLED, NULL,
				 dgettext("app-launcher", "Open"));
	lv_obj_add_event_cb(open_btn, open_accept_button, LV_EVENT_CLICKED, state);

	open_update_rows(state);
}

static void open_cleanup(void *opaque)
{
	open_release_icons(opaque);
}

static int open_choose(open_state *state)
{
	struct aux_lv_app_host host = {
		.width = 560,
		.height = 480,
		.domain = "app-launcher",
		.title = N_("Open with"),
		.transparent = true,
		.build = open_build,
		.event = open_event,
		.back = open_back,
		.cleanup = open_cleanup,
		.opaque = state,
	};
	shell_prefs prefs;
	gui_window_caps caps;
	uint32_t dpi;
	int result;

	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs, NULL);
	host.output = state->output;
	host.dpi = prefs.dpi;
	dpi = aux_lv_app_output_dpi(host.output, host.dpi, &caps);
	if (caps.width && caps.height) {
		host.width = caps.width;
		host.height = caps.height;
		host.x = 0;
		host.y = 0;
	} else {
		host.width = shell_prefs_scale(host.width, dpi);
		host.height = shell_prefs_scale(host.height, dpi);
	}
	result = aux_lv_app_run(&host);
	if (!result && state->error) {
		errno = state->error;
		return -1;
	}
	return result;
}

static int open_with(
	open_state *state, const char *id, gui_app_launcher_options *options
)
{
	const gui_app_launcher_backend *backend = gui_app_launcher_posix_backend();
	const gui_app_registry_entry *app = gui_app_registry_find(&state->registry, id);
	const char *path = state->path;
	gui_app_launcher_request request;
	char *absolute = NULL;
	size_t used;
	int result = -1, saved;

	if (app && app->activity && path[0] != '/') {
		if (!(absolute = malloc(GUI_APP_LAUNCHER_PATH_MAX)))
			return -1;
		if (!getcwd(absolute, GUI_APP_LAUNCHER_PATH_MAX))
			goto done;
		used = strlen(absolute);
		if (snprintf(absolute + used, GUI_APP_LAUNCHER_PATH_MAX - used, "/%s", path) >=
		    (int)(GUI_APP_LAUNCHER_PATH_MAX - used)) {
			errno = ENAMETOOLONG;
			goto done;
		}
		path = absolute;
	}
	options->registry = &state->registry;
	options->default_app_id = id;
	if (gui_app_launcher_resolve(path, &state->info, options, &request) == 0)
		result = backend->execute(NULL, &request);
done:
	saved = errno;
	free(absolute);
	errno = saved;
	return result;
}

/* Packages are looked up only when no program of the image is the default. */
static int open_default(open_state *state, char *id, size_t size)
{
	if (gui_app_registry_get_default(&state->registry, state->media_type, id, size) == 0)
		return 0;
	if (errno != ENOENT)
		return -1;
	if (gui_app_registry_add_packages(&state->registry) < 0)
		perror("open: packages");
	return gui_app_registry_get_default(&state->registry, state->media_type, id, size);
}

int open_main(int argc, char **argv)
{
	static const struct option long_options[] = {
		{ "display", required_argument, NULL, 'd' },
		{ "choose", no_argument, NULL, 'c' },
		{ "help", no_argument, NULL, 'h' },
		{ NULL, 0, NULL, 0 },
	};
	open_state *state = calloc(1, sizeof(*state));
	const gui_app_launcher_backend *backend = gui_app_launcher_posix_backend();
	gui_app_launcher_options options = { 0 };
	gui_app_launcher_request request;
	const char *path = NULL;
	unsigned display = 0;
	bool choose = false;
	int option, result = 1;

	if (!state) {
		perror("open");
		return 1;
	}
	while ((option = getopt_long(argc, argv, "d:ch", long_options, NULL)) != -1) {
		switch (option) {
		case 'd':
			if (open_parse_unsigned(optarg, WINDOW_OUTPUT_INDEX_MAX, &display) < 0) {
				open_usage(argv[0]);
				free(state);
				return 2;
			}
			break;
		case 'c':
			choose = true;
			break;
		case 'h':
			open_usage(argv[0]);
			free(state);
			return 0;
		default:
			open_usage(argv[0]);
			free(state);
			return 2;
		}
	}
	if (argc - optind != 1) {
		open_usage(argv[0]);
		free(state);
		return 2;
	}
	path = argv[optind];
	state->path = path;
	state->output = display;
	if (backend->inspect(NULL, path, &state->info) < 0) {
		perror("open");
		goto done;
	}
	options.display = display;
	options.pass_display = true;
	if (S_ISDIR(state->info.mode) || !S_ISREG(state->info.mode) ||
	    (state->info.mode & (S_IXUSR | S_IXGRP | S_IXOTH))) {
		if (gui_app_launcher_resolve(path, &state->info, &options, &request) < 0) {
			perror("open");
			goto done;
		}
		if (backend->execute(NULL, &request) < 0) {
			perror("open");
			goto done;
		}
		result = 0;
		goto done;
	}
	state->media_type = gui_app_launcher_detect_type(path, &state->info);
	if (!state->media_type) {
		perror("open: detect type");
		goto done;
	}
	if (gui_app_registry_query(&state->registry) < 0) {
		perror("open: application registry");
		goto done;
	}
	{
		char id[GUI_APP_REGISTRY_ID_MAX];

		if (choose) {
			if (gui_app_registry_add_packages(&state->registry) < 0)
				perror("open: packages");
		} else if (open_default(state, id, sizeof(id)) == 0) {
			if (open_with(state, id, &options) < 0) {
				perror("open");
				goto done;
			}
			result = 0;
			goto done;
		} else if (errno != ENOENT) {
			perror("open: default application");
			goto done;
		}
	}
	if (open_capable_apps(state) < 0) {
		perror("open: capable applications");
		goto done;
	}
	if (open_choose(state) < 0) {
		perror("open: dialog");
		goto done;
	}
	if (!state->accepted) {
		result = 0;
		goto done;
	}
	if (state->always_use &&
	    gui_app_registry_set_default(&state->registry, state->media_type,
					 state->selected_id) < 0) {
		perror("open: save default");
		goto done;
	}
	if (open_with(state, state->selected_id, &options) < 0) {
		perror("open");
		goto done;
	}
	result = 0;
done:
	open_release_icons(state);
	gui_app_registry_clear(&state->registry);
	free(state);
	return result;
}
