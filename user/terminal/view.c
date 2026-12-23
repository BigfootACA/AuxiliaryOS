/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "view.h"
#include <gui/lvgl-fonts.h>
#include <stdlib.h>
#include <string.h>

#define TERMINAL_VIEW_FONT_MIN 8U
#define TERMINAL_VIEW_FONT_MAX 32U

struct terminal_view {
	terminal_app *app;
	lv_obj_t *object;
	const lv_font_t *font;
	uint32_t font_px;
	gui_terminal cells;
	char *arena;
	size_t arena_size;
	bool valid;
	bool in_resize;
};

static lv_color_t view_color(gui_color color)
{
	return lv_color_make(color.red, color.green, color.blue);
}

static size_t view_encode(uint32_t code, char out[4])
{
	if (code < 0x80) {
		out[0] = (char)code;
		return 1;
	}
	if (code < 0x800) {
		out[0] = (char)(0xc0 | (code >> 6));
		out[1] = (char)(0x80 | (code & 0x3f));
		return 2;
	}
	if (code < 0x10000) {
		out[0] = (char)(0xe0 | (code >> 12));
		out[1] = (char)(0x80 | ((code >> 6) & 0x3f));
		out[2] = (char)(0x80 | (code & 0x3f));
		return 3;
	}
	out[0] = (char)(0xf0 | (code >> 18));
	out[1] = (char)(0x80 | ((code >> 12) & 0x3f));
	out[2] = (char)(0x80 | ((code >> 6) & 0x3f));
	out[3] = (char)(0x80 | (code & 0x3f));
	return 4;
}

static lv_color_t view_background(
	const gui_terminal *view, const gui_terminal_cell *cell
)
{
	gui_color color = cell->background_indexed ?
		view->palette[cell->background_index] : cell->background;
	gui_color foreground;

	if (((cell->attributes & GUI_TERMINAL_INVERSE) != 0) ^
		view->reverse_video) {
		foreground = cell->foreground_indexed ?
			view->palette[cell->foreground_index] : cell->foreground;
		color = foreground;
	}
	return view_color(color);
}

static lv_color_t view_foreground(
	const gui_terminal *view, const gui_terminal_cell *cell
)
{
	gui_color foreground = cell->foreground_indexed ?
		view->palette[cell->foreground_index] : cell->foreground;
	gui_color background = cell->background_indexed ?
		view->palette[cell->background_index] : cell->background;

	if (cell->attributes & GUI_TERMINAL_DIM)
		foreground = gui_theme_blend(background, foreground, 128);
	if (((cell->attributes & GUI_TERMINAL_INVERSE) != 0) ^
		view->reverse_video) {
		foreground = background;
	}
	return view_color(foreground);
}

static void view_fill(lv_layer_t *layer, const lv_area_t *area, lv_color_t color)
{
	lv_draw_rect_dsc_t rect;

	lv_draw_rect_dsc_init(&rect);
	rect.bg_color = color;
	rect.bg_opa = LV_OPA_COVER;
	lv_draw_rect(layer, &rect, area);
}

static void view_label(
	terminal_view *view, lv_layer_t *layer, int32_t x, int32_t y,
		const char *text, lv_color_t color, int32_t width, int32_t height
)
{
	lv_draw_label_dsc_t label;
	lv_area_t area = {x, y, x + width - 1, y + height - 1};

	lv_draw_label_dsc_init(&label);
	label.font = view->font ?: LV_FONT_DEFAULT;
	label.color = color;
	label.text = text;
	/* LVGL may hand the draw task to another SW draw unit after this call. */
	label.text_local = 1;
	label.flag = LV_TEXT_FLAG_EXPAND;
	lv_draw_label(layer, &label, &area);
}

static void view_draw_row(
	terminal_view *view, lv_layer_t *layer, const gui_terminal_cell *cells,
		int32_t x, int32_t y, int32_t cell_w, int32_t cell_h, lv_color_t base
)
{
	size_t column = 0;

	while (column < view->cells.columns) {
		lv_color_t color = view_background(&view->cells, &cells[column]);
		size_t end = column + 1;

		while (end < view->cells.columns && lv_color_eq(
			color, view_background(&view->cells, &cells[end])))
			end++;
		if (!lv_color_eq(color, base)) {
			lv_area_t area = {
				x + (int32_t)column * cell_w, y,
				x + (int32_t)end * cell_w - 1, y + cell_h - 1,
			};
			view_fill(layer, &area, color);
		}
		column = end;
	}

	column = 0;
	while (column < view->cells.columns) {
		const gui_terminal_cell *cell = &cells[column];
		lv_color_t foreground;
		size_t start, end, used = 0;

		if (cell->continuation || (cell->attributes & GUI_TERMINAL_HIDDEN) ||
		    (!cell->combining_count && (!cell->code || cell->code == ' '))) {
			column++;
			continue;
		}
		start = column;
		end = column;
		foreground = view_foreground(&view->cells, cell);
		while (end < view->cells.columns && used + 8 < view->arena_size) {
			const gui_terminal_cell *next = &cells[end];
			char encoded[4];
			size_t length;

			if (next->continuation ||
			    (next->attributes & GUI_TERMINAL_HIDDEN))
				break;
			if (next->code == ' ' && !next->combining_count) {
				if (end + 1 < view->cells.columns && cells[end + 1].code != ' ' &&
				    lv_color_eq(foreground,
					view_foreground(&view->cells, &cells[end + 1]))) {
					view->arena[used++] = ' ';
					end++;
					continue;
				}
				break;
			}
			if (!lv_color_eq(foreground,
				view_foreground(&view->cells, next)))
				break;
			length = view_encode(next->code ?: ' ', encoded);
			if (used + length + 4U * next->combining_count >=
			    view->arena_size)
				break;
			memcpy(view->arena + used, encoded, length);
			used += length;
			for (unsigned index = 0; index < next->combining_count; index++) {
				length = view_encode(next->combining[index], encoded);
				memcpy(view->arena + used, encoded, length);
				used += length;
			}
			end++;
		}
		if (used) {
			view->arena[used] = '\0';
			view_label(view, layer, x + (int32_t)start * cell_w, y,
				view->arena, foreground,
				(int32_t)(end - start) * cell_w, cell_h);
		}
		for (size_t index = start; index < end; index++) {
			const gui_terminal_cell *decor = &cells[index];
			lv_color_t color;
			lv_area_t area;

			if (!(decor->attributes &
			      (GUI_TERMINAL_UNDERLINE | GUI_TERMINAL_STRIKETHROUGH)) ||
			    (decor->attributes & GUI_TERMINAL_HIDDEN))
				continue;
			color = view_foreground(&view->cells, decor);
			if (decor->attributes & GUI_TERMINAL_UNDERLINE)
				area = (lv_area_t){x + (int32_t)index * cell_w,
					y + cell_h - 2, x + (int32_t)(index + 1) * cell_w - 1,
					y + cell_h - 1}, view_fill(layer, &area, color);
			if (decor->attributes & GUI_TERMINAL_STRIKETHROUGH)
				area = (lv_area_t){x + (int32_t)index * cell_w,
					y + cell_h / 2, x + (int32_t)(index + 1) * cell_w - 1,
					y + cell_h / 2}, view_fill(layer, &area, color);
		}
		column = end > start ? end : start + 1;
	}
}

static int terminal_view_resize(terminal_view *view, unsigned columns,
	unsigned rows)
{
	terminal_app *app = view->app;
	lv_area_t area;

	if (columns < 20)
		columns = 20;
	if (columns > TERMINAL_MAX_COLUMNS)
		columns = TERMINAL_MAX_COLUMNS;
	if (rows < 6)
		rows = 6;
	if (rows > TERMINAL_MAX_ROWS)
		rows = TERMINAL_MAX_ROWS;
	if (terminal_app_resize_screen(app, columns, rows) < 0 ||
	    terminal_app_resize_pty(app) < 0)
		return -1;
	lv_obj_get_content_coords(view->object, &area);
	app->terminal_frame = (gui_rect){
		.x = area.x1, .y = area.y1,
		.width = (uint32_t)lv_area_get_width(&area),
		.height = (uint32_t)lv_area_get_height(&area),
	};
	return terminal_view_sync(view, true);
}

static void terminal_view_draw(lv_event_t *event)
{
	terminal_view *view = lv_event_get_user_data(event);
	lv_layer_t *layer = lv_event_get_layer(event);
	lv_area_t area;
	int32_t cell_w, cell_h;
	lv_color_t base;
	int32_t offset;

	if (!view || !layer || !view->valid)
		return;
	lv_obj_get_content_coords(view->object, &area);
	cell_w = (int32_t)view->app->cell_width;
	cell_h = (int32_t)view->app->cell_height;
	base = view_color(view->cells.reverse_video ? view->cells.default_foreground :
		view->cells.default_background);
	view_fill(layer, &area, base);
	offset = (int32_t)view->app->scroll_pixels;
	if (offset > 0 && view->app->view_offset < view->app->history_count) {
		const gui_terminal_cell *line = terminal_line_at(view->app,
			view->app->history_sequence - view->app->view_offset - 1U);
		if (line)
			view_draw_row(view, layer, line, area.x1, area.y1 + offset - cell_h,
				cell_w, cell_h, base);
	}
	for (size_t row = 0; row < view->cells.rows; row++) {
		int32_t y = area.y1 + offset + (int32_t)row * cell_h;

		if (y > layer->_clip_area.y2 || y + cell_h - 1 < layer->_clip_area.y1)
			continue;
		view_draw_row(view, layer,
			&view->cells.cells[row * view->cells.columns], area.x1, y,
			cell_w, cell_h, base);
	}
	if (!view->app->view_offset && view->app->screen.cursor_visible &&
	    view->app->screen.cursor_row < view->cells.rows &&
	    view->app->screen.cursor_column < view->cells.columns) {
		lv_area_t cursor = {
			area.x1 + (int32_t)view->app->screen.cursor_column * cell_w,
			area.y1 + offset + (int32_t)view->app->screen.cursor_row * cell_h,
			area.x1 + (int32_t)(view->app->screen.cursor_column + 1) * cell_w - 1,
			area.y1 + offset + (int32_t)(view->app->screen.cursor_row + 1) * cell_h - 1,
		};
		lv_draw_rect_dsc_t rect;

		lv_draw_rect_dsc_init(&rect);
		rect.bg_color = view_color(view->app->theme.foreground);
		rect.bg_opa = LV_OPA_50;
		lv_draw_rect(layer, &rect, &cursor);
	}
	if (view->app->selection_handles && terminal_selection_available(view->app)) {
		terminal_selection_point points[2] = {
			view->app->selection_anchor, view->app->selection_focus
		};
		uint64_t top = view->app->history_sequence - view->app->view_offset;
		int32_t radius = cell_h / 3;

		for (unsigned index = 0; index < 2; index++) {
			if (points[index].line < top ||
			    points[index].line >= top + view->cells.rows)
				continue;
			int32_t x = area.x1 + (int32_t)(points[index].column +
				(index ? 1U : 0U)) * cell_w;
			int32_t y = area.y1 + offset +
				(int32_t)(points[index].line - top + 1U) * cell_h;
			lv_draw_rect_dsc_t handle;
			lv_area_t handle_area = {x - radius, y - radius,
				x + radius, y + radius};

			lv_draw_rect_dsc_init(&handle);
			handle.bg_color = lv_color_hex(0x6750a4);
			handle.bg_opa = LV_OPA_COVER;
			handle.radius = LV_RADIUS_CIRCLE;
			lv_draw_rect(layer, &handle, &handle_area);
		}
	}
}

static void terminal_view_size(lv_event_t *event)
{
	terminal_view *view = lv_event_get_user_data(event);
	lv_area_t area;

	if (!view || view->in_resize)
		return;
	lv_obj_get_content_coords(view->object, &area);
	view->in_resize = true;
	(void)terminal_view_resize(view,
		(unsigned)(lv_area_get_width(&area) / view->app->cell_width),
		(unsigned)(lv_area_get_height(&area) / view->app->cell_height));
	view->in_resize = false;
}

static void terminal_view_delete(lv_event_t *event)
{
	terminal_view *view = lv_event_get_user_data(event);

	if (view)
		view->object = NULL;
}

static void terminal_view_pointer(lv_event_t *event)
{
	terminal_view *view = lv_event_get_user_data(event);
	lv_indev_t *indev = lv_event_get_indev(event);
	lv_point_t point;
	lv_event_code_t code = lv_event_get_code(event);

	if (!view || !indev)
		return;
	lv_indev_get_point(indev, &point);
	if (code == LV_EVENT_PRESSED)
		(void)terminal_app_selection_begin(view->app, point.x, point.y, 0, false);
	else if (code == LV_EVENT_PRESSING)
		(void)terminal_app_selection_update(view->app, point.x, point.y, 0, false);
	else if (code == LV_EVENT_RELEASED) {
		(void)terminal_app_selection_update(view->app, point.x, point.y, 0, false);
		view->app->selecting = false;
		view->app->touch_selecting = false;
		view->app->selection_handles = false;
	}
	(void)terminal_view_sync(view, true);
}

terminal_view *terminal_view_create(lv_obj_t *parent, terminal_app *app,
	uint32_t font_px)
{
	terminal_view *view;

	if (!parent || !app || !(view = calloc(1, sizeof(*view))))
		return NULL;
	view->app = app;
	view->font_px = font_px;
	if (view->font_px < TERMINAL_VIEW_FONT_MIN)
		view->font_px = TERMINAL_VIEW_FONT_MIN;
	if (view->font_px > TERMINAL_VIEW_FONT_MAX)
		view->font_px = TERMINAL_VIEW_FONT_MAX;
	view->font = aux_lv_font_mono_px(view->font_px);
	if (!view->font)
		view->font = LV_FONT_DEFAULT;
	view->arena_size = 65536U;
	view->arena = malloc(view->arena_size);
	view->object = lv_obj_create(parent);
	if (!view->arena || !view->object) {
		terminal_view_destroy(view);
		return NULL;
	}
	lv_obj_set_width(view->object, LV_PCT(100));
	lv_obj_set_flex_grow(view->object, 1);
	lv_obj_set_style_pad_all(view->object, 0, 0);
	lv_obj_set_style_border_width(view->object, 0, 0);
	lv_obj_remove_flag(view->object, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(view->object, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE);
	lv_obj_add_event_cb(view->object, terminal_view_draw, LV_EVENT_DRAW_MAIN, view);
	lv_obj_add_event_cb(view->object, terminal_view_size, LV_EVENT_SIZE_CHANGED, view);
	lv_obj_add_event_cb(view->object, terminal_view_pointer, LV_EVENT_PRESSED, view);
	lv_obj_add_event_cb(view->object, terminal_view_pointer, LV_EVENT_PRESSING, view);
	lv_obj_add_event_cb(view->object, terminal_view_pointer, LV_EVENT_RELEASED, view);
	lv_obj_add_event_cb(view->object, terminal_view_delete, LV_EVENT_DELETE, view);
	view->app->cell_width = (uint32_t)lv_font_get_glyph_width(view->font, 'M', 0);
	view->app->cell_height = (uint32_t)lv_font_get_line_height(view->font);
	view->valid = terminal_view_sync(view, true) == 0;
	return view;
}

void terminal_view_destroy(terminal_view *view)
{
	if (!view)
		return;
	if (view->object)
		lv_obj_delete(view->object);
	free(view->arena);
	free(view);
}

lv_obj_t *terminal_view_object(terminal_view *view)
{
	return view ? view->object : NULL;
}

int terminal_view_set_font(terminal_view *view, uint32_t font_px)
{
	if (!view)
		return -1;
	if (font_px < TERMINAL_VIEW_FONT_MIN)
		font_px = TERMINAL_VIEW_FONT_MIN;
	if (font_px > TERMINAL_VIEW_FONT_MAX)
		font_px = TERMINAL_VIEW_FONT_MAX;
	view->font_px = font_px;
	view->font = aux_lv_font_mono_px(font_px);
	if (!view->font)
		view->font = LV_FONT_DEFAULT;
	view->app->cell_width = (uint32_t)lv_font_get_glyph_width(view->font, 'M', 0);
	view->app->cell_height = (uint32_t)lv_font_get_line_height(view->font);
	if (view->app->tsm) {
		lv_area_t area;
		unsigned columns, rows;

		lv_obj_get_content_coords(view->object, &area);
		columns = (unsigned)(lv_area_get_width(&area) / view->app->cell_width);
		rows = (unsigned)(lv_area_get_height(&area) / view->app->cell_height);
		if (columns && rows && terminal_view_resize(view, columns, rows) < 0)
			return -1;
	}
	lv_obj_invalidate(view->object);
	return 0;
}

int terminal_view_sync(terminal_view *view, bool full)
{
	lv_area_t area;
	unsigned columns, rows;

	if (!view || !view->object || !view->app->tsm)
		return -1;
	lv_obj_get_content_coords(view->object, &area);
	columns = (unsigned)(lv_area_get_width(&area) / view->app->cell_width);
	rows = (unsigned)(lv_area_get_height(&area) / view->app->cell_height);
	if (columns < 20U)
		columns = 20U;
	if (rows < 6U)
		rows = 6U;
	if (columns > TERMINAL_MAX_COLUMNS)
		columns = TERMINAL_MAX_COLUMNS;
	if (rows > TERMINAL_MAX_ROWS)
		rows = TERMINAL_MAX_ROWS;
	if (columns != view->app->screen.columns || rows != view->app->screen.rows) {
		if (terminal_app_resize_screen(view->app, columns, rows) < 0 ||
		    terminal_app_resize_pty(view->app) < 0)
			return -1;
	}
	view->app->terminal_frame = (gui_rect){
		.x = area.x1, .y = area.y1,
		.width = (uint32_t)lv_area_get_width(&area),
		.height = (uint32_t)lv_area_get_height(&area),
	};
	if (terminal_app_build_view(view->app, &view->cells) < 0)
		return -1;
	view->valid = true;
	/* A VTE update can damage a row without changing the widget geometry. */
	if (full || view->app->dirty || view->app->content_mutated)
		lv_obj_invalidate(view->object);
	return 0;
}

int terminal_view_handle_pointer(
	terminal_view *view, const struct window_event *event
)
{
	if (!view || !event)
		return -1;
	return terminal_app_handle_event(view->app, event);
}
