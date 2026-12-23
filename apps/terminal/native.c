/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native adapter for the shared terminal model used by the XML application. */

#include "terminal-private.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-fonts.h>
#include <ipcbus.h>
#include <linux/input-event-codes.h>
#include <limits.h>
#include <pthread.h>
#include <poll.h>
#include <script/script.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define TERM_PENDING_MAX (4U * 1024U * 1024U)
#define TERM_TEXT_ARENA 65536U
#define TERM_FONT_MIN 9
#define TERM_FONT_MAX 32

struct term_state {
	struct aux_app_native_host host;
	terminal_app app;
	gui_terminal view;
	lv_obj_t *canvas;
	int font_px;
	char *text_arena;
	size_t text_capacity;
	pthread_mutex_t pending_lock;
	char *pending;
	size_t pending_length;
	size_t pending_capacity;
	pthread_t reader;
	bool reader_started;
	bool reader_stop;
	bool reader_eof;
	int reader_error;
	atomic_bool emit_events;
	bool pending_lock_initialized;
	bool view_valid;
	bool in_draw;
};

static lv_color_t term_lv(gui_color color)
{
	return lv_color_make(color.red, color.green, color.blue);
}

static size_t term_encode(uint32_t code, char out[4])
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
	if (code <= 0x10ffff) {
		out[0] = (char)(0xf0 | (code >> 18));
		out[1] = (char)(0x80 | ((code >> 12) & 0x3f));
		out[2] = (char)(0x80 | ((code >> 6) & 0x3f));
		out[3] = (char)(0x80 | (code & 0x3f));
		return 4;
	}
	out[0] = '?';
	return 1;
}

static lv_color_t term_cell_background(
	const gui_terminal *view, const gui_terminal_cell *cell
)
{
	gui_color color;

	color = cell->background_indexed ?
		view->palette[cell->background_index] : cell->background;
	if (((cell->attributes & GUI_TERMINAL_INVERSE) != 0) ^
		view->reverse_video)
		color = cell->foreground_indexed ?
			view->palette[cell->foreground_index] : cell->foreground;
	return term_lv(color);
}

static lv_color_t term_cell_foreground(
	const gui_terminal *view, const gui_terminal_cell *cell
)
{
	gui_color foreground, background, swap;

	foreground = cell->foreground_indexed ?
		view->palette[cell->foreground_index] : cell->foreground;
	background = cell->background_indexed ?
		view->palette[cell->background_index] : cell->background;
	if (cell->attributes & GUI_TERMINAL_DIM)
		foreground = gui_theme_blend(background, foreground, 128);
	if (((cell->attributes & GUI_TERMINAL_INVERSE) != 0) ^
		view->reverse_video) {
		swap = foreground;
		foreground = background;
		background = swap;
	}
	return term_lv(foreground);
}

static void term_fill(
	lv_layer_t *layer, const lv_area_t *area, lv_color_t color
)
{
	lv_draw_rect_dsc_t rect;

	lv_draw_rect_dsc_init(&rect);
	rect.bg_color = color;
	rect.bg_opa = LV_OPA_COVER;
	lv_draw_rect(layer, &rect, area);
}

static void term_text(
	struct term_state *st, lv_layer_t *layer, int32_t x, int32_t y,
		const char *text, lv_color_t color, int32_t width, int32_t height
)
{
	lv_draw_label_dsc_t label;
	lv_area_t area = {x, y, x + width - 1, y + height - 1};

	lv_draw_label_dsc_init(&label);
	label.font = aux_lv_font_mono_px(st->font_px);
	if (!label.font)
		label.font = LV_FONT_DEFAULT;
	label.color = color;
	label.text = text;
	label.text_local = 0;
	label.flag = LV_TEXT_FLAG_EXPAND;
	lv_draw_label(layer, &label, &area);
}

static void term_draw_row(
	struct term_state *st, lv_layer_t *layer, const gui_terminal_cell *cells,
		unsigned columns, int32_t x, int32_t y, int32_t cell_w, int32_t cell_h,
		lv_color_t base
)
{
	unsigned column = 0;

	while (column < columns) {
		lv_color_t color = term_cell_background(&st->view, &cells[column]);
		unsigned end = column + 1;

		while (end < columns && lv_color_eq(
			color, term_cell_background(&st->view, &cells[end])))
			end++;
		if (!lv_color_eq(color, base)) {
			lv_area_t area = {
				x + (int32_t)column * cell_w, y,
				x + (int32_t)end * cell_w - 1, y + cell_h - 1,
			};
			term_fill(layer, &area, color);
		}
		column = end;
	}

	column = 0;
	while (column < columns) {
		const gui_terminal_cell *cell = &cells[column];
		lv_color_t foreground;
		unsigned start, end;
		size_t used = 0;

		if (cell->continuation || (cell->attributes & GUI_TERMINAL_HIDDEN) ||
		    (!cell->combining_count && (!cell->code || cell->code == ' '))) {
			column++;
			continue;
		}
		start = column;
		foreground = term_cell_foreground(&st->view, cell);
		end = column;
		while (end < columns && used + 8 < st->text_capacity) {
			const gui_terminal_cell *next = &cells[end];
			char encoded[4];
			size_t length;

			if (next->continuation ||
			    (next->attributes & GUI_TERMINAL_HIDDEN))
				break;
			if (next->code == ' ' && !next->combining_count) {
				if (end + 1 < columns && cells[end + 1].code != ' ' &&
				    lv_color_eq(foreground,
					term_cell_foreground(&st->view, &cells[end + 1]))) {
					st->text_arena[used++] = ' ';
					end++;
					continue;
				}
				break;
			}
			if (!lv_color_eq(foreground,
				term_cell_foreground(&st->view, next)))
				break;
			length = term_encode(next->code ?: ' ', encoded);
			if (used + length + 4U * next->combining_count >=
			    st->text_capacity)
				break;
			memcpy(st->text_arena + used, encoded, length);
			used += length;
			for (unsigned index = 0; index < next->combining_count; index++) {
				length = term_encode(next->combining[index], encoded);
				memcpy(st->text_arena + used, encoded, length);
				used += length;
			}
			end++;
		}
		if (used) {
			st->text_arena[used] = '\0';
			term_text(st, layer, x + (int32_t)start * cell_w, y,
				st->text_arena, foreground,
				(int32_t)(end - start) * cell_w, cell_h);
		}
		for (unsigned index = start; index < end; index++) {
			const gui_terminal_cell *decor = &cells[index];
			lv_color_t decor_color;
			lv_area_t area;

			if (!(decor->attributes &
			      (GUI_TERMINAL_UNDERLINE | GUI_TERMINAL_STRIKETHROUGH)) ||
			    (decor->attributes & GUI_TERMINAL_HIDDEN))
				continue;
			decor_color = term_cell_foreground(&st->view, decor);
			if (decor->attributes & GUI_TERMINAL_UNDERLINE) {
				area = (lv_area_t){
					x + (int32_t)index * cell_w, y + cell_h - 2,
					x + (int32_t)(index + 1) * cell_w - 1, y + cell_h - 1,
				};
				term_fill(layer, &area, decor_color);
			}
			if (decor->attributes & GUI_TERMINAL_STRIKETHROUGH) {
				area = (lv_area_t){
					x + (int32_t)index * cell_w, y + cell_h / 2,
					x + (int32_t)(index + 1) * cell_w - 1, y + cell_h / 2,
				};
				term_fill(layer, &area, decor_color);
			}
		}
		column = end > start ? end : start + 1;
	}
}

static void term_sync_view(struct term_state *st, bool full)
{
	if (!st || !st->app.tsm || !st->canvas)
		return;
	if (terminal_app_build_view(&st->app, &st->view) < 0)
		return;
	st->view_valid = true;
	if (full) {
		lv_obj_invalidate(st->canvas);
	} else if (st->app.damage) {
		lv_area_t box;
		lv_obj_get_content_coords(st->canvas, &box);
		for (size_t row = 0; row < st->app.screen.rows; row++) {
			lv_area_t area;

			if (!st->app.damage[row])
				continue;
			area = (lv_area_t){
				box.x1, box.y1 + (int32_t)row * (int32_t)st->app.cell_height,
				box.x2, box.y1 + (int32_t)(row + 1) *
					(int32_t)st->app.cell_height - 1,
			};
			lv_obj_invalidate_area(st->canvas, &area);
			st->app.damage[row] = false;
		}
	}
	if (st->host.request_redraw)
		st->host.request_redraw(st->host.ctx);
}

static int term_resize_grid(struct term_state *st, unsigned columns, unsigned rows)
{
	if (!st || !st->app.initialized)
		return 0;
	if (columns < 20)
		columns = 20;
	if (columns > TERMINAL_MAX_COLUMNS)
		columns = TERMINAL_MAX_COLUMNS;
	if (rows < 6)
		rows = 6;
	if (rows > TERMINAL_MAX_ROWS)
		rows = TERMINAL_MAX_ROWS;
	if (columns == st->app.screen.columns && rows == st->app.screen.rows)
		return 0;
	if (terminal_app_resize_screen(&st->app, columns, rows) < 0 ||
	    terminal_app_resize_pty(&st->app) < 0)
		return -1;
	if (st->canvas) {
		lv_area_t area;

		lv_obj_get_content_coords(st->canvas, &area);
		st->app.terminal_frame = (gui_rect) {
			.x = area.x1, .y = area.y1,
			.width = (uint32_t)lv_area_get_width(&area),
			.height = (uint32_t)lv_area_get_height(&area),
		};
	}
	term_sync_view(st, true);
	return 0;
}

static void term_draw_post_cb(lv_event_t *event)
{
	struct term_state *st = lv_event_get_user_data(event);
	lv_obj_t *object = lv_event_get_target(event);
	lv_layer_t *layer = lv_event_get_layer(event);
	lv_area_t box;
	const lv_font_t *font;
	int32_t cell_w, cell_h;
	unsigned columns, rows;
	lv_color_t base;

	if (!st || !st->view_valid || !layer || st->in_draw)
		return;
	lv_obj_get_content_coords(object, &box);
	if (lv_area_get_width(&box) <= 8 || lv_area_get_height(&box) <= 8)
		return;
	font = aux_lv_font_mono_px(st->font_px);
	if (!font)
		font = LV_FONT_DEFAULT;
	cell_w = lv_font_get_glyph_width(font, 'M', 0);
	cell_h = lv_font_get_line_height(font) + 2;
	if (cell_w < 6)
		cell_w = 6;
	if (cell_h < 10)
		cell_h = 10;
	columns = (unsigned)(lv_area_get_width(&box) / cell_w);
	rows = (unsigned)(lv_area_get_height(&box) / cell_h);
	if (columns < 20)
		columns = 20;
	if (rows < 6)
		rows = 6;
	if (columns > TERMINAL_MAX_COLUMNS)
		columns = TERMINAL_MAX_COLUMNS;
	if (rows > TERMINAL_MAX_ROWS)
		rows = TERMINAL_MAX_ROWS;
	if (columns != st->app.screen.columns || rows != st->app.screen.rows) {
		st->in_draw = true;
		(void)term_resize_grid(st, columns, rows);
		st->in_draw = false;
	}
	base = term_lv(st->view.reverse_video ? st->view.default_foreground :
		st->view.default_background);
	term_fill(layer, &box, base);
	for (unsigned row = 0; row < st->view.rows; row++) {
		int32_t y = box.y1 + (int32_t)row * cell_h;
		lv_area_t clip = layer->_clip_area;

		if (y > clip.y2 || y + cell_h - 1 < clip.y1)
			continue;
		term_draw_row(st, layer,
			&st->view.cells[row * st->view.columns],
			(unsigned)st->view.columns, box.x1, y, cell_w, cell_h, base);
	}
	if (!st->app.view_offset && st->app.screen.cursor_visible &&
	    st->app.screen.cursor_row < st->view.rows &&
	    st->app.screen.cursor_column < st->view.columns) {
		lv_area_t cursor = {
			box.x1 + (int32_t)st->app.screen.cursor_column * cell_w,
			box.y1 + (int32_t)st->app.screen.cursor_row * cell_h,
			box.x1 + (int32_t)(st->app.screen.cursor_column + 1) * cell_w - 1,
			box.y1 + (int32_t)(st->app.screen.cursor_row + 1) * cell_h - 1,
		};
		lv_draw_rect_dsc_t rect;

		lv_draw_rect_dsc_init(&rect);
		rect.bg_color = term_lv(st->app.theme.foreground);
		rect.bg_opa = LV_OPA_50;
		lv_draw_rect(layer, &rect, &cursor);
	}
}

static void term_pending_append(struct term_state *st, const char *data, size_t length)
{
	char *grown;
	size_t capacity;

	if (!length)
		return;
	pthread_mutex_lock(&st->pending_lock);
	if (length > TERM_PENDING_MAX) {
		data += length - TERM_PENDING_MAX;
		length = TERM_PENDING_MAX;
	}
	if (st->pending_length + length > TERM_PENDING_MAX) {
		size_t drop = st->pending_length + length - TERM_PENDING_MAX;

		if (drop >= st->pending_length)
			st->pending_length = 0;
		else {
			memmove(st->pending, st->pending + drop,
				st->pending_length - drop);
			st->pending_length -= drop;
		}
	}
	if (st->pending_length + length > st->pending_capacity) {
		capacity = st->pending_capacity ?: 4096U;
		while (capacity < st->pending_length + length)
			capacity *= 2U;
		if (capacity > TERM_PENDING_MAX)
			capacity = TERM_PENDING_MAX;
		grown = realloc(st->pending, capacity);
		if (!grown) {
			pthread_mutex_unlock(&st->pending_lock);
			return;
		}
		st->pending = grown;
		st->pending_capacity = capacity;
	}
	memcpy(st->pending + st->pending_length, data, length);
	st->pending_length += length;
	pthread_mutex_unlock(&st->pending_lock);
}

static void *term_reader_main(void *opaque)
{
	struct term_state *st = opaque;
	char buffer[8192];
	struct pollfd pollfd;

	pollfd.fd = st->app.pty_fd;
	pollfd.events = POLLIN | POLLHUP | POLLERR;
	while (!st->reader_stop) {
		int result = poll(&pollfd, 1, -1);
		ssize_t length;

		if (result < 0) {
			if (errno == EINTR)
				continue;
			if (!st->reader_stop)
				st->reader_error = errno;
			break;
		}
		if (!pollfd.revents)
			continue;
		length = read(st->app.pty_fd, buffer, sizeof(buffer));
		if (length > 0) {
			term_pending_append(st, buffer, (size_t)length);
			if (atomic_load(&st->emit_events) && st->host.emit_event)
				(void)st->host.emit_event(st->host.ctx, "on_term_output",
					"term_view", "output", NULL);
			continue;
		}
		if (length < 0 && (errno == EINTR || errno == EAGAIN ||
				 errno == EWOULDBLOCK))
			continue;
		st->reader_eof = true;
		if (atomic_load(&st->emit_events) && st->host.emit_event)
			(void)st->host.emit_event(st->host.ctx, "on_term_output",
				"term_view", "eof", NULL);
		break;
	}
	return NULL;
}

static int term_reader_start(struct term_state *st)
{
	if (st->reader_started || st->app.pty_fd < 0)
		return 0;
	st->reader_stop = false;
	st->reader_eof = false;
	st->reader_error = 0;
	if (pthread_create(&st->reader, NULL, term_reader_main, st) != 0) {
		errno = EAGAIN;
		return -1;
	}
	st->reader_started = true;
	return 0;
}

static void term_reader_stop(struct term_state *st)
{
	int fd;

	if (!st->reader_started)
		return;
	st->reader_stop = true;
	fd = st->app.pty_fd;
	if (fd >= 0) {
		(void)close(fd);
		st->app.pty_fd = -1;
	}
	(void)pthread_join(st->reader, NULL);
	st->reader_started = false;
}

static int term_pump(struct term_state *st)
{
	char *data = NULL;
	size_t length;
	int saved;

	pthread_mutex_lock(&st->pending_lock);
	if (st->pending_length) {
		data = malloc(st->pending_length);
		if (data) {
			memcpy(data, st->pending, st->pending_length);
			length = st->pending_length;
			st->pending_length = 0;
		} else
			length = 0;
	} else
		length = 0;
	pthread_mutex_unlock(&st->pending_lock);
	if (data) {
		int result = terminal_app_feed_output(&st->app, data, length);

		saved = errno;
		free(data);
		if (result < 0) {
			errno = saved;
			return -1;
		}
	}
	if (st->reader_eof) {
		st->app.pty_eof = true;
		if (st->app.child_running) {
			pid_t child = waitpid(st->app.child, &st->app.child_status,
				WNOHANG);

			if (child == st->app.child) {
				st->app.child_running = false;
				st->app.child_status_valid = true;
			}
		}
		if (!st->app.child_running)
			st->app.running = false;
	}
	if (length)
		term_sync_view(st, false);
	return 0;
}

static int term_send(struct term_state *st, const void *data, size_t length)
{
	if (!st || !st->app.initialized || st->app.pty_fd < 0) {
		errno = ENODEV;
		return -1;
	}
	(void)terminal_app_scroll(&st->app, -(int64_t)st->app.view_offset);
	if (terminal_app_queue_input(&st->app, data, length) < 0)
		return -1;
	return terminal_app_flush_input(&st->app);
}

static int term_write(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const char *text;
	size_t length;

	(void)count;
	(void)result;
	text = ipcbus_value_as_string(args[0].value, &length);
	if (!text)
		return -1;
	return term_send(st, text, length);
}

static int term_send_byte(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int64_t value;
	unsigned char byte;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &value) || value < 0 || value > 255) {
		errno = EINVAL;
		return -1;
	}
	byte = (unsigned char)value;
	return term_send(st, &byte, 1);
}

static int term_key(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const char *name;
	const char *sequence = NULL;
	char generated[8];

	(void)count;
	(void)result;
	name = ipcbus_value_as_string(args[0].value, NULL);
	if (!name)
		return -1;
	if (!strcmp(name, "up"))
		sequence = st->app.screen.application_cursor_keys ? "\033OA" : "\033[A";
	else if (!strcmp(name, "down"))
		sequence = st->app.screen.application_cursor_keys ? "\033OB" : "\033[B";
	else if (!strcmp(name, "right"))
		sequence = st->app.screen.application_cursor_keys ? "\033OC" : "\033[C";
	else if (!strcmp(name, "left"))
		sequence = st->app.screen.application_cursor_keys ? "\033OD" : "\033[D";
	else if (!strcmp(name, "home"))
		sequence = "\033[H";
	else if (!strcmp(name, "end"))
		sequence = "\033[F";
	else if (!strcmp(name, "pageup"))
		sequence = "\033[5~";
	else if (!strcmp(name, "pagedown"))
		sequence = "\033[6~";
	else if (!strcmp(name, "insert"))
		sequence = "\033[2~";
	else if (!strcmp(name, "delete"))
		sequence = "\033[3~";
	else if (!strcmp(name, "escape"))
		sequence = "\033";
	else if (!strcmp(name, "enter"))
		sequence = "\r";
	else if (!strcmp(name, "backspace"))
		sequence = "\177";
	else if (!strcmp(name, "tab"))
		sequence = "\t";
	else if (name[0] == 'c' && name[1] == 't' && name[2] == 'r' &&
		 name[3] == 'l' && name[4] && !name[5]) {
		generated[0] = (char)(name[4] & 0x1f);
		return term_send(st, generated, 1);
	}
	if (!sequence) {
		errno = EINVAL;
		return -1;
	}
	return term_send(st, sequence, strlen(sequence));
}

static int term_clear(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (!st || !st->app.tsm)
		return 0;
	if (terminal_app_feed_output(&st->app, "\033[2J\033[H", 7) < 0)
		return -1;
	term_sync_view(st, true);
	return 0;
}

static int term_scroll(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int64_t lines = 0;

	(void)count;
	(void)result;
	if (!st || !st->app.tsm)
		return 0;
	(void)ipcbus_value_as_int(args[0].value, &lines);
	if (terminal_app_scroll(&st->app, lines) < 0)
		return -1;
	term_sync_view(st, true);
	return 0;
}

static int term_font_size(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int64_t delta = 0;

	(void)count;
	if (!st)
		return -1;
	(void)ipcbus_value_as_int(args[0].value, &delta);
	st->font_px += (int)delta;
	if (st->font_px < TERM_FONT_MIN)
		st->font_px = TERM_FONT_MIN;
	if (st->font_px > TERM_FONT_MAX)
		st->font_px = TERM_FONT_MAX;
	if (st->canvas)
		lv_obj_invalidate(st->canvas);
	if (st->host.request_redraw)
		st->host.request_redraw(st->host.ctx);
	result->value = ipcbus_value_int(st->font_px);
	return result->value ? 0 : -1;
}

static int term_pump_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	return term_pump(st);
}

static int term_copy_text(struct term_state *st, script_value *result)
{
	terminal_selection_point first, last;
	size_t capacity = 4096, used = 0;
	char *text;

	if (!terminal_selection_available(&st->app)) {
		result->value = ipcbus_value_string("");
		return result->value ? 0 : -1;
	}
	terminal_selection_bounds(&st->app, &first, &last);
	text = malloc(capacity);
	if (!text)
		return -1;
	for (uint64_t line = first.line;; line++) {
		const gui_terminal_cell *cells = terminal_line_at(&st->app, line);
		size_t begin = line == first.line ? first.column : 0;
		size_t end = line == last.line ? last.column + 1 : st->app.screen.columns;

		if (!cells) {
			free(text);
			errno = ERANGE;
			return -1;
		}
		if (begin && cells[begin].continuation)
			begin--;
		while (end > begin && (cells[end - 1].continuation ||
			(cells[end - 1].code == ' ' && !cells[end - 1].combining_count)))
			end--;
		for (size_t column = begin; column < end; column++) {
			char encoded[4];
			size_t length;

			if (cells[column].continuation)
				continue;
			length = term_encode(cells[column].code ?: ' ', encoded);
			if (used + length + 5U >= capacity) {
				char *grown = realloc(text, capacity * 2U);

				if (!grown) {
					free(text);
					return -1;
				}
				text = grown;
				capacity *= 2U;
			}
			memcpy(text + used, encoded, length);
			used += length;
			for (unsigned index = 0; index < cells[column].combining_count;
			     index++) {
				length = term_encode(cells[column].combining[index], encoded);
				if (used + length + 1 >= capacity) {
					char *grown = realloc(text, capacity * 2U);

					if (!grown) {
						free(text);
						return -1;
					}
					text = grown;
					capacity *= 2U;
				}
				memcpy(text + used, encoded, length);
				used += length;
			}
		}
		if (line == last.line)
			break;
		if (used + 2 >= capacity) {
			char *grown = realloc(text, capacity * 2U);

			if (!grown) {
				free(text);
				return -1;
			}
			text = grown;
			capacity *= 2U;
		}
		text[used++] = '\n';
	}
	text[used] = '\0';
	result->value = ipcbus_value_string(text);
	free(text);
	return result->value ? 0 : -1;
}

static int term_copy(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);

	(void)args;
	(void)count;
	return st ? term_copy_text(st, result) : -1;
}

static int term_paste(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const char *text;
	size_t length;
	char *framed;
	int result_code;

	(void)count;
	(void)result;
	text = ipcbus_value_as_string(args[0].value, &length);
	if (!st || !text)
		return -1;
	if (!st->app.screen.bracketed_paste)
		return term_send(st, text, length);
	framed = malloc(length + 12U);
	if (!framed)
		return -1;
	memcpy(framed, "\033[200~", 6);
	memcpy(framed + 6, text, length);
	memcpy(framed + 6 + length, "\033[201~", 6);
	result_code = term_send(st, framed, length + 12U);
	free(framed);
	return result_code;
}

static int term_search(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const char *query;
	ipcbus_value *map;
	int found;

	(void)count;
	if (!st || !(query = ipcbus_value_as_string(args[0].value, NULL)))
		return -1;
	if (terminal_app_search_begin(&st->app) < 0 ||
	    terminal_app_search_clear(&st->app) < 0 ||
	    (query[0] && terminal_app_search_insert(&st->app, query,
		strlen(query)) < 0))
		return -1;
	found = terminal_app_search_next(&st->app, false);
	if (found < 0)
		return -1;
	term_sync_view(st, true);
	map = ipcbus_value_map();
	if (!map || ipcbus_value_set(map, "found", ipcbus_value_bool(found > 0)) < 0 ||
	    ipcbus_value_set(map, "not_found",
		ipcbus_value_bool(found == 0)) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int term_search_step(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int found;

	(void)args;
	(void)count;
	if (!st)
		return -1;
	found = terminal_app_search_next(&st->app, false);
	if (found < 0)
		return -1;
	term_sync_view(st, true);
	result->value = ipcbus_value_bool(found > 0);
	return result->value ? 0 : -1;
}

static int term_search_prev(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int found;

	(void)args;
	(void)count;
	if (!st)
		return -1;
	found = terminal_app_search_next(&st->app, true);
	if (found < 0)
		return -1;
	term_sync_view(st, true);
	result->value = ipcbus_value_bool(found > 0);
	return result->value ? 0 : -1;
}

static int term_open_serial(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const char *path;
	int64_t speed;

	(void)count;
	(void)result;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!st || !path || !ipcbus_value_as_int(args[1].value, &speed) ||
	    speed < 1 || speed > UINT_MAX) {
		errno = EINVAL;
		return -1;
	}
	term_reader_stop(st);
	if (terminal_app_open_serial(&st->app, path, (unsigned)speed) < 0)
		return -1;
	if (term_reader_start(st) < 0)
		return -1;
	term_sync_view(st, true);
	return 0;
}

static int term_serial_defaults(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	terminal_serial_settings settings;
	ipcbus_value *map;

	(void)script;
	(void)args;
	(void)count;
	terminal_serial_settings_load(&settings);
	map = ipcbus_value_map();
	if (!map || ipcbus_value_set(map, "port",
		ipcbus_value_string(settings.port)) < 0 ||
	    ipcbus_value_set(map, "baud",
		ipcbus_value_int((int64_t)settings.speed)) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int term_serial_save(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	terminal_serial_settings settings = {0};
	const char *port;
	int64_t speed;

	(void)script;
	(void)count;
	(void)result;
	port = ipcbus_value_as_string(args[0].value, NULL);
	if (!port || !ipcbus_value_as_int(args[1].value, &speed) ||
	    speed < 1 || speed > UINT_MAX) {
		errno = EINVAL;
		return -1;
	}
	snprintf(settings.port, sizeof(settings.port), "%s", port);
	settings.speed = (unsigned)speed;
	return terminal_serial_settings_save(&settings);
}

static int term_serial_ports(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	char (*ports)[TERMINAL_SERIAL_PATH_MAX];
	size_t count_ports;
	ipcbus_value *array;

	(void)script;
	(void)args;
	(void)count;
	ports = calloc(64, TERMINAL_SERIAL_PATH_MAX);
	array = ipcbus_value_array();
	if (!ports || !array) {
		free(ports);
		ipcbus_value_free(array);
		return -1;
	}
	count_ports = terminal_serial_ports(ports, 64);
	for (size_t index = 0; index < count_ports; index++) {
		ipcbus_value *value = ipcbus_value_string(ports[index]);

		if (!value || ipcbus_value_append(array, value) < 0) {
			ipcbus_value_free(value);
			ipcbus_value_free(array);
			free(ports);
			return -1;
		}
	}
	free(ports);
	result->value = array;
	return 0;
}

static int term_status(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	ipcbus_value *map;

	(void)args;
	(void)count;
	if (!st)
		return -1;
	map = ipcbus_value_map();
	if (!map || ipcbus_value_set(map, "running",
		ipcbus_value_bool(st->app.running)) < 0 ||
	    ipcbus_value_set(map, "rows",
		ipcbus_value_int((int64_t)st->app.screen.rows)) < 0 ||
	    ipcbus_value_set(map, "columns",
		ipcbus_value_int((int64_t)st->app.screen.columns)) < 0 ||
	    ipcbus_value_set(map, "scrollback",
		ipcbus_value_int((int64_t)st->app.history_count)) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int term_active(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	bool active;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_bool(args[0].value, &active)) {
		errno = EINVAL;
		return -1;
	}
	atomic_store(&st->emit_events, active);
	return 0;
}

static const script_api term_apis[] = {
	{"term.write", "s", '-', term_write},
	{"term.send_byte", "i", '-', term_send_byte},
	{"term.key", "s", '-', term_key},
	{"term.clear", "", '-', term_clear},
	{"term.scroll", "i", '-', term_scroll},
	{"term.font_size", "i", 'i', term_font_size},
	{"term.pump", "", '-', term_pump_api},
	{"term.copy", "", 's', term_copy},
	{"term.paste", "s", '-', term_paste},
	{"term.search", "s", 'v', term_search},
	{"term.search_next", "", 'b', term_search_step},
	{"term.search_previous", "", 'b', term_search_prev},
	{"term.open_serial", "si", '-', term_open_serial},
	{"term.serial_defaults", "", 'v', term_serial_defaults},
	{"term.serial_save", "si", '-', term_serial_save},
	{"term.serial_ports", "", 'v', term_serial_ports},
	{"term.status", "", 'v', term_status},
	{"term.active", "b", '-', term_active},
};

static void term_widget_event(lv_event_t *event)
{
	struct term_state *st = lv_event_get_user_data(event);
	lv_event_code_t code = lv_event_get_code(event);
	lv_indev_t *indev;
	lv_point_t point;

	if (!st)
		return;
	if (code == LV_EVENT_DELETE) {
		st->canvas = NULL;
		return;
	}
	if (code == LV_EVENT_SIZE_CHANGED) {
		lv_area_t area;
		const lv_font_t *font = aux_lv_font_mono_px(st->font_px);
		int32_t cell_w = font ? lv_font_get_glyph_width(font, 'M', 0) : 8;
		int32_t cell_h = font ? lv_font_get_line_height(font) + 2 : 16;

		lv_obj_get_content_coords(st->canvas, &area);
		st->app.terminal_frame = (gui_rect) {
			.x = area.x1, .y = area.y1,
			.width = (uint32_t)lv_area_get_width(&area),
			.height = (uint32_t)lv_area_get_height(&area),
		};
		st->app.cell_width = (uint32_t)(cell_w > 0 ? cell_w : 8);
		st->app.cell_height = (uint32_t)(cell_h > 0 ? cell_h : 16);
		(void)term_resize_grid(st,
			(unsigned)(lv_area_get_width(&area) / st->app.cell_width),
			(unsigned)(lv_area_get_height(&area) / st->app.cell_height));
		return;
	}
	if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING &&
	    code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST)
		return;
	indev = lv_event_get_indev(event);
	if (!indev)
		return;
	lv_indev_get_point(indev, &point);
	if (code == LV_EVENT_PRESSED)
		(void)terminal_app_selection_begin(&st->app, point.x, point.y, 0, false);
	else if (code == LV_EVENT_PRESSING)
		(void)terminal_app_selection_update(&st->app, point.x, point.y, 0, false);
	else if (code == LV_EVENT_RELEASED) {
		(void)terminal_app_selection_update(&st->app, point.x, point.y, 0, false);
		st->app.selecting = false;
		st->app.touch_selecting = false;
		st->app.selection_handles = false;
		if (st->host.emit_event)
			(void)st->host.emit_event(st->host.ctx, "on_selection",
				"term_view", "selected", NULL);
	}
	term_sync_view(st, true);
}

static lv_obj_t *term_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct term_state *st = opaque;
	lv_obj_t *box;
	terminal_config config = {
		.backend = &terminal_posix_backend,
		.command = "/bin/sh",
		.columns = TERMINAL_DEFAULT_COLUMNS,
		.rows = TERMINAL_DEFAULT_ROWS,
		.scrollback_rows = TERMINAL_DEFAULT_SCROLLBACK,
	};

	(void)tag;
	box = lv_obj_create(parent);
	if (!box)
		return NULL;
	lv_obj_set_style_pad_all(box, 8, 0);
	lv_obj_set_style_border_width(box, 0, 0);
	lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE);
	st->canvas = box;
	if (terminal_app_init_model(&st->app, &config) < 0 ||
	    terminal_app_start(&st->app, 80, 24) < 0 ||
	    term_reader_start(st) < 0) {
		st->canvas = NULL;
		lv_obj_del(box);
		return NULL;
	}
	{
		lv_area_t area;
		const lv_font_t *font = aux_lv_font_mono_px(st->font_px);

		lv_obj_get_content_coords(box, &area);
		st->app.terminal_frame = (gui_rect) {
			.x = area.x1, .y = area.y1,
			.width = (uint32_t)lv_area_get_width(&area),
			.height = (uint32_t)lv_area_get_height(&area),
		};
		st->app.cell_width = (uint32_t)(font ?
			lv_font_get_glyph_width(font, 'M', 0) : 8);
		st->app.cell_height = (uint32_t)(font ?
			lv_font_get_line_height(font) + 2 : 16);
	}
	lv_obj_add_event_cb(box, term_draw_post_cb, LV_EVENT_DRAW_POST, st);
	lv_obj_add_event_cb(box, term_widget_event, LV_EVENT_SIZE_CHANGED, st);
	lv_obj_add_event_cb(box, term_widget_event, LV_EVENT_PRESSED, st);
	lv_obj_add_event_cb(box, term_widget_event, LV_EVENT_PRESSING, st);
	lv_obj_add_event_cb(box, term_widget_event, LV_EVENT_RELEASED, st);
	lv_obj_add_event_cb(box, term_widget_event, LV_EVENT_PRESS_LOST, st);
	lv_obj_add_event_cb(box, term_widget_event, LV_EVENT_DELETE, st);
	term_resize_grid(st, 80, 24);
	term_sync_view(st, true);
	return box;
}

static void term_fini(void *opaque)
{
	struct term_state *st = opaque;

	if (!st)
		return;
	term_reader_stop(st);
	if (st->app.initialized)
		(void)terminal_app_destroy(&st->app);
	if (st->pending_lock_initialized)
		pthread_mutex_destroy(&st->pending_lock);
	free(st->pending);
	free(st->text_arena);
	free(st);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct term_state *st;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !host->register_widget) {
		errno = EINVAL;
		return -1;
	}
	st = calloc(1, sizeof(*st));
	if (!st)
		return -1;
	st->host = *host;
	atomic_init(&st->emit_events, true);
	st->font_px = 14;
	st->text_capacity = TERM_TEXT_ARENA;
	st->text_arena = malloc(st->text_capacity);
	if (!st->text_arena || pthread_mutex_init(&st->pending_lock, NULL) != 0) {
		term_fini(st);
		errno = ENOMEM;
		return -1;
	}
	st->pending_lock_initialized = true;
	if (host->register_widget(host->ctx, "aux_terminal",
		term_create_widget, st) < 0 ||
	    host->register_apis(host->ctx, term_apis,
		sizeof(term_apis) / sizeof(*term_apis), st) < 0) {
		term_fini(st);
		return -1;
	}
	if (fini_out)
		*fini_out = term_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
