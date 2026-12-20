/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Native extension library for org.auxiliaryos.terminal.
 * Direct ANSI-color + cursor LVGL canvas renderer backed by libtsm + PTY.
 */

#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-fonts.h>
#include <ipcbus.h>
#include <libtsm.h>
#include <pty.h>
#include <script/script.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define TERM_MAX_COLS 120U
#define TERM_MAX_ROWS 48U
#define TERM_SB_LINES 500U
#define TERM_ARENA_SZ 16384U

#define CELL_FLAG_HAS_FG  (1U << 0)
#define CELL_FLAG_HAS_BG  (1U << 1)
#define CELL_FLAG_INVERSE (1U << 2)
#define CELL_FLAG_UNDER   (1U << 3)

struct term_cell {
	uint32_t cp;
	uint8_t fr, fg, fb;
	uint8_t br, bg, bb;
	uint8_t flags;
};

struct term_state {
	struct aux_app_native_host host;
	int master_fd;
	pid_t child;
	lv_obj_t *canvas;
	lv_timer_t *timer;
	struct tsm_screen *screen;
	struct tsm_vte *vte;
	int font_px;
	unsigned int cols;
	unsigned int rows;
	unsigned int cursor_x;
	unsigned int cursor_y;
	struct term_cell *cells;
	char *text_arena;
};

static size_t encode_utf8(uint32_t cp, char out[4])
{
	if (cp < 0x20 || cp == 0x7f) {
		out[0] = ' ';
		return 1;
	}
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xc0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3f));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xe0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
		out[2] = (char)(0x80 | (cp & 0x3f));
		return 3;
	}
	if (cp <= 0x10ffff) {
		out[0] = (char)(0xf0 | (cp >> 18));
		out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
		out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
		out[3] = (char)(0x80 | (cp & 0x3f));
		return 4;
	}
	out[0] = '?';
	return 1;
}

static void term_vte_write_cb(
	struct tsm_vte *vte, const char *u8, size_t len, void *opaque
)
{
	struct term_state *st = opaque;

	(void)vte;
	if (st && st->master_fd >= 0 && u8 && len)
		(void)write(st->master_fd, u8, len);
}

static int term_sync_cell_cb(
	struct tsm_screen *con, uint64_t id, const uint32_t *ch, size_t len,
	unsigned int width, unsigned int posx, unsigned int posy,
	const struct tsm_screen_attr *attr, tsm_age_t age, void *opaque
)
{
	struct term_state *st = opaque;
	struct term_cell *c;

	(void)con;
	(void)id;
	(void)width;
	(void)age;
	if (!st || !st->cells || posy >= st->rows || posx >= st->cols)
		return 0;
	c = &st->cells[posy * TERM_MAX_COLS + posx];
	c->cp = (len > 0 && ch) ? ch[0] : ' ';
	c->flags = 0;
	if (attr) {
		if (attr->fccode != TSM_COLOR_FOREGROUND) {
			c->fr = attr->fr;
			c->fg = attr->fg;
			c->fb = attr->fb;
			c->flags |= CELL_FLAG_HAS_FG;
		}
		if (attr->bccode != TSM_COLOR_BACKGROUND) {
			c->br = attr->br;
			c->bg = attr->bg;
			c->bb = attr->bb;
			c->flags |= CELL_FLAG_HAS_BG;
		}
		if (attr->inverse)
			c->flags |= CELL_FLAG_INVERSE;
		if (attr->underline)
			c->flags |= CELL_FLAG_UNDER;
	}
	return 0;
}

static void term_sync_screen(struct term_state *st)
{
	if (!st || !st->screen || !st->cells)
		return;
	(void)tsm_screen_draw(st->screen, term_sync_cell_cb, st);
	st->cursor_x = tsm_screen_get_cursor_x(st->screen);
	st->cursor_y = tsm_screen_get_cursor_y(st->screen);
	if (st->canvas)
		lv_obj_invalidate(st->canvas);
	if (st->host.request_redraw)
		st->host.request_redraw(st->host.ctx);
}

static void term_resize_grid_nosync(
	struct term_state *st, unsigned int cols, unsigned int rows
)
{
	if (cols < 20)
		cols = 20;
	if (cols > TERM_MAX_COLS)
		cols = TERM_MAX_COLS;
	if (rows < 6)
		rows = 6;
	if (rows > TERM_MAX_ROWS)
		rows = TERM_MAX_ROWS;
	if (cols == st->cols && rows == st->rows)
		return;
	st->cols = cols;
	st->rows = rows;
	if (st->screen)
		(void)tsm_screen_resize(st->screen, cols, rows);
	if (st->master_fd >= 0) {
		struct winsize ws = {
			.ws_row = (unsigned short)rows,
			.ws_col = (unsigned short)cols,
		};
		(void)ioctl(st->master_fd, TIOCSWINSZ, &ws);
	}
	if (st->screen && st->cells) {
		(void)tsm_screen_draw(st->screen, term_sync_cell_cb, st);
		st->cursor_x = tsm_screen_get_cursor_x(st->screen);
		st->cursor_y = tsm_screen_get_cursor_y(st->screen);
	}
}

static lv_color_t cell_fg_color(
	const struct term_cell *c, lv_color_t def_fg, lv_color_t def_bg
)
{
	lv_color_t fg = (c->flags & CELL_FLAG_HAS_FG) ?
		lv_color_make(c->fr, c->fg, c->fb) : def_fg;
	lv_color_t bg = (c->flags & CELL_FLAG_HAS_BG) ?
		lv_color_make(c->br, c->bg, c->bb) : def_bg;

	return (c->flags & CELL_FLAG_INVERSE) ? bg : fg;
}

static bool cell_has_bg(
	const struct term_cell *c, lv_color_t def_fg, lv_color_t *out
)
{
	if (c->flags & CELL_FLAG_INVERSE) {
		*out = (c->flags & CELL_FLAG_HAS_FG) ?
			lv_color_make(c->fr, c->fg, c->fb) : def_fg;
		return true;
	}
	if (c->flags & CELL_FLAG_HAS_BG) {
		*out = lv_color_make(c->br, c->bg, c->bb);
		return true;
	}
	return false;
}

static bool color_eq(lv_color_t a, lv_color_t b)
{
	return a.red == b.red && a.green == b.green && a.blue == b.blue;
}

static void term_draw_post_cb(lv_event_t *e)
{
	struct term_state *st = lv_event_get_user_data(e);
	lv_obj_t *obj = lv_event_get_target(e);
	lv_layer_t *layer = lv_event_get_layer(e);
	lv_area_t box;
	const lv_font_t *font;
	int32_t cell_w, cell_h, w, h;
	unsigned int vis_cols, vis_rows;
	lv_color_t def_fg, def_bg;
	size_t arena_used = 0;

	if (!st || !st->cells || !layer)
		return;
	lv_obj_get_content_coords(obj, &box);
	w = lv_area_get_width(&box);
	h = lv_area_get_height(&box);
	if (w <= 8 || h <= 8)
		return;
	font = aux_lv_font_mono_px(st->font_px);
	if (!font)
		font = LV_FONT_DEFAULT;
	cell_h = lv_font_get_line_height(font) + 2;
	cell_w = lv_font_get_glyph_width(font, 'M', 0);
	if (cell_w < 6)
		cell_w = (int32_t)(st->font_px * 6 / 10);
	if (cell_h < 10)
		cell_h = 14;
	vis_cols = (unsigned int)(w / cell_w);
	vis_rows = (unsigned int)(h / cell_h);
	if (vis_cols < 20)
		vis_cols = 20;
	if (vis_cols > TERM_MAX_COLS)
		vis_cols = TERM_MAX_COLS;
	if (vis_rows < 6)
		vis_rows = 6;
	if (vis_rows > TERM_MAX_ROWS)
		vis_rows = TERM_MAX_ROWS;
	if (vis_cols != st->cols || vis_rows != st->rows)
		term_resize_grid_nosync(st, vis_cols, vis_rows);

	def_fg = lv_obj_get_style_text_color(obj, 0);
	def_bg = lv_obj_get_style_bg_color(obj, 0);

	for (unsigned int r = 0; r < st->rows; r++) {
		int32_t y0 = box.y1 + (int32_t)(r * (unsigned int)cell_h);
		int32_t y1 = y0 + cell_h - 1;
		const struct term_cell *row = &st->cells[r * TERM_MAX_COLS];
		unsigned int c = 0;

		if (y0 > box.y2 || y0 > layer->_clip_area.y2)
			break;
		if (y1 < layer->_clip_area.y1)
			continue;
		/* Pass 1: batched non-default background rectangles. */
		while (c < st->cols) {
			lv_color_t bg;

			if (!cell_has_bg(&row[c], def_fg, &bg)) {
				c++;
				continue;
			}
			unsigned int end = c + 1;

			while (end < st->cols) {
				lv_color_t nbg;

				if (!cell_has_bg(&row[end], def_fg, &nbg) ||
				    !color_eq(bg, nbg))
					break;
				end++;
			}
			lv_draw_rect_dsc_t rd;
			lv_area_t ra = {
				box.x1 + (int32_t)(c * (unsigned int)cell_w),
				y0,
				box.x1 + (int32_t)(end * (unsigned int)cell_w) - 1,
				y1,
			};
			lv_draw_rect_dsc_init(&rd);
			rd.bg_color = bg;
			rd.bg_opa = LV_OPA_COVER;
			lv_draw_rect(layer, &rd, &ra);
			c = end;
		}
		/* Pass 2: batched same-color UTF-8 text runs. */
		c = 0;
		while (c < st->cols) {
			lv_color_t fg;
			unsigned int start, end;
			size_t run_start = arena_used;

			if (row[c].cp == ' ' || row[c].cp == 0) {
				c++;
				continue;
			}
			start = c;
			fg = cell_fg_color(&row[c], def_fg, def_bg);
			end = c;
			while (end < st->cols) {
				lv_color_t nfg;
				char utf[4];
				size_t ulen;

				if (row[end].cp == ' ' || row[end].cp == 0) {
					/* Absorb single space inside same-color run. */
					if (end + 1 < st->cols &&
					    row[end + 1].cp != ' ' &&
					    row[end + 1].cp != 0 &&
					    color_eq(fg, cell_fg_color(
						&row[end + 1], def_fg, def_bg))) {
						if (arena_used + 2 >= TERM_ARENA_SZ)
							break;
						st->text_arena[arena_used++] = ' ';
						end++;
						continue;
					}
					break;
				}
				nfg = cell_fg_color(&row[end], def_fg, def_bg);
				if (!color_eq(fg, nfg))
					break;
				ulen = encode_utf8(row[end].cp, utf);
				if (arena_used + ulen + 1 >= TERM_ARENA_SZ)
					break;
				memcpy(st->text_arena + arena_used, utf, ulen);
				arena_used += ulen;
				end++;
			}
			if (arena_used > run_start) {
				lv_draw_label_dsc_t ld;
				lv_area_t la = {
					box.x1 + (int32_t)(start * (unsigned int)cell_w),
					y0,
					box.x2,
					y1,
				};

				st->text_arena[arena_used++] = '\0';
				lv_draw_label_dsc_init(&ld);
				ld.font = font;
				ld.color = fg;
				ld.text = st->text_arena + run_start;
				ld.text_local = 0;
				ld.flag = LV_TEXT_FLAG_EXPAND;
				lv_draw_label(layer, &ld, &la);
			}
			c = end > start ? end : start + 1;
		}
	}

	/* Pass 3: solid block cursor. */
	if (st->cursor_x < st->cols && st->cursor_y < st->rows) {
		lv_draw_rect_dsc_t cd;
		lv_area_t ca = {
			box.x1 + (int32_t)(st->cursor_x * (unsigned int)cell_w),
			box.y1 + (int32_t)(st->cursor_y * (unsigned int)cell_h),
			box.x1 + (int32_t)((st->cursor_x + 1U) * (unsigned int)cell_w) - 1,
			box.y1 + (int32_t)((st->cursor_y + 1U) * (unsigned int)cell_h) - 1,
		};

		if (ca.y2 <= box.y2) {
			lv_draw_rect_dsc_init(&cd);
			cd.bg_color = def_fg;
			cd.bg_opa = LV_OPA_50;
			cd.radius = 2;
			lv_draw_rect(layer, &cd, &ca);
		}
	}
}

static int term_start_shell(struct term_state *st)
{
	int mfd = -1, sfd = -1, flags;
	struct winsize ws = {
		.ws_row = (unsigned short)st->rows,
		.ws_col = (unsigned short)st->cols,
	};
	pid_t pid;

	if (st->master_fd >= 0)
		return 0;
	if (openpty(&mfd, &sfd, NULL, NULL, &ws) < 0)
		return -1;
	pid = fork();
	if (pid < 0) {
		close(mfd);
		close(sfd);
		return -1;
	}
	if (pid == 0) {
		static char *const argv[] = {"/bin/sh", NULL};

		close(mfd);
		setsid();
		(void)ioctl(sfd, TIOCSCTTY, 0);
		(void)dup2(sfd, 0);
		(void)dup2(sfd, 1);
		(void)dup2(sfd, 2);
		if (sfd > 2)
			close(sfd);
		setenv("TERM", "xterm-256color", 1);
		setenv("HOME", "/", 1);
		execv("/bin/sh", argv);
		_exit(127);
	}
	close(sfd);
	flags = fcntl(mfd, F_GETFL, 0);
	if (flags >= 0)
		(void)fcntl(mfd, F_SETFL, flags | O_NONBLOCK);
	st->master_fd = mfd;
	st->child = pid;
	return 0;
}

static void term_poll_cb(lv_timer_t *timer)
{
	struct term_state *st = lv_timer_get_user_data(timer);
	char chunk[2048];
	ssize_t n;
	bool dirty = false;

	if (!st || st->master_fd < 0 || !st->vte)
		return;
	for (int iter = 0; iter < 8; iter++) {
		n = read(st->master_fd, chunk, sizeof(chunk));
		if (n <= 0)
			break;
		tsm_vte_input(st->vte, chunk, (size_t)n);
		dirty = true;
	}
	if (dirty)
		term_sync_screen(st);
}

static void term_widget_deleted(lv_event_t *e)
{
	struct term_state *st = lv_event_get_user_data(e);

	if (st)
		st->canvas = NULL;
}

static lv_obj_t *term_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct term_state *st = opaque;
	lv_obj_t *box;

	(void)tag;
	term_start_shell(st);
	box = lv_obj_create(parent);
	if (!box)
		return NULL;
	lv_obj_set_style_pad_all(box, 8, 0);
	lv_obj_set_style_border_width(box, 0, 0);
	lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(box, term_draw_post_cb, LV_EVENT_DRAW_POST, st);
	lv_obj_add_event_cb(box, term_widget_deleted, LV_EVENT_DELETE, st);
	st->canvas = box;
	if (!st->timer)
		st->timer = lv_timer_create(term_poll_cb, 16, st);
	term_sync_screen(st);
	return box;
}

static int term_write(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(s);
	const char *text;
	size_t len = 0;

	(void)count;
	(void)result;
	if (!st || st->master_fd < 0) {
		errno = ENODEV;
		return -1;
	}
	text = ipcbus_value_as_string(args[0].value, &len);
	if (!text) {
		errno = EINVAL;
		return -1;
	}
	tsm_screen_sb_reset(st->screen);
	if (len > 0 && write(st->master_fd, text, len) < 0)
		return -1;
	return 0;
}

static int term_send_byte(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(s);
	int64_t code = 0;
	unsigned char b;

	(void)count;
	(void)result;
	if (!st || st->master_fd < 0) {
		errno = ENODEV;
		return -1;
	}
	if (!ipcbus_value_as_int(args[0].value, &code) ||
	    code < 0 || code > 255) {
		errno = EINVAL;
		return -1;
	}
	tsm_screen_sb_reset(st->screen);
	b = (unsigned char)code;
	return write(st->master_fd, &b, 1) == 1 ? 0 : -1;
}

static int term_clear(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(s);

	(void)args;
	(void)count;
	(void)result;
	if (!st || !st->screen)
		return 0;
	tsm_screen_sb_reset(st->screen);
	tsm_screen_erase_screen(st->screen, false);
	tsm_screen_move_to(st->screen, 0, 0);
	if (st->master_fd >= 0)
		(void)write(st->master_fd, "\x0c", 1);
	term_sync_screen(st);
	return 0;
}

static int term_scroll(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(s);
	int64_t lines = 0;

	(void)count;
	(void)result;
	if (!st || !st->screen)
		return 0;
	(void)ipcbus_value_as_int(args[0].value, &lines);
	if (lines < 0)
		tsm_screen_sb_up(st->screen, (unsigned int)(-lines));
	else if (lines > 0)
		tsm_screen_sb_down(st->screen, (unsigned int)lines);
	else
		tsm_screen_sb_reset(st->screen);
	term_sync_screen(st);
	return 0;
}

static int term_font_size(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(s);
	int64_t delta = 0;

	(void)count;
	if (!st)
		return -1;
	(void)ipcbus_value_as_int(args[0].value, &delta);
	st->font_px += (int)delta;
	if (st->font_px < 10)
		st->font_px = 10;
	if (st->font_px > 24)
		st->font_px = 24;
	if (st->canvas)
		lv_obj_invalidate(st->canvas);
	if (st->host.request_redraw)
		st->host.request_redraw(st->host.ctx);
	result->value = ipcbus_value_int(st->font_px);
	return result->value ? 0 : -1;
}

static const script_api term_apis[] = {
	{"term.write", "s", '-', term_write},
	{"term.send_byte", "i", '-', term_send_byte},
	{"term.clear", "", '-', term_clear},
	{"term.scroll", "i", '-', term_scroll},
	{"term.font_size", "i", 'i', term_font_size},
};

static void term_fini(void *opaque)
{
	struct term_state *st = opaque;

	if (!st)
		return;
	if (st->timer)
		lv_timer_delete(st->timer);
	if (st->master_fd >= 0)
		close(st->master_fd);
	if (st->child > 0) {
		(void)kill(st->child, SIGHUP);
		(void)waitpid(st->child, NULL, WNOHANG);
	}
	if (st->vte)
		tsm_vte_unref(st->vte);
	if (st->screen)
		tsm_screen_unref(st->screen);
	free(st->cells);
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
	if (!st) {
		errno = ENOMEM;
		return -1;
	}
	st->host = *host;
	st->master_fd = -1;
	st->font_px = 14;
	st->cols = 64;
	st->rows = 20;
	st->cells = calloc(TERM_MAX_ROWS * TERM_MAX_COLS, sizeof(*st->cells));
	st->text_arena = malloc(TERM_ARENA_SZ);
	if (!st->cells || !st->text_arena ||
	    tsm_screen_new(&st->screen, NULL, NULL) < 0 ||
	    tsm_screen_resize(st->screen, st->cols, st->rows) < 0 ||
	    tsm_vte_new(&st->vte, st->screen, term_vte_write_cb, st,
			NULL, NULL) < 0) {
		term_fini(st);
		errno = ENOMEM;
		return -1;
	}
	tsm_screen_set_max_sb(st->screen, TERM_SB_LINES);
	if (host->register_widget(host->ctx, "aux_terminal",
				  term_create_widget, st) < 0 ||
	    host->register_apis(host->ctx, term_apis,
				sizeof(term_apis) / sizeof(*term_apis),
				st) < 0) {
		term_fini(st);
		return -1;
	}
	if (fini_out)
		*fini_out = term_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
