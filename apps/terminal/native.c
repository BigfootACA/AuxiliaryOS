/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.terminal (libtsm VT100 + PTY). */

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

#define TERM_COLS 72U
#define TERM_ROWS 24U
#define TERM_SB_LINES 500U

struct term_state {
	const struct aux_app_native_host *host;
	int master_fd;
	pid_t child;
	lv_obj_t *label;
	lv_timer_t *timer;
	struct tsm_screen *screen;
	struct tsm_vte *vte;
	int font_px;
	char *render_buf;
	size_t render_cap;
};

struct term_draw_ctx {
	char *buf;
	size_t cap;
	size_t used;
	unsigned int rows;
	unsigned int cols;
	unsigned int last_row;
	unsigned int row_len[TERM_ROWS];
	char grid[TERM_ROWS][TERM_COLS * 4 + 1];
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

static int term_draw_cell_cb(
	struct tsm_screen *con, uint64_t id, const uint32_t *ch, size_t len,
	unsigned int width, unsigned int posx, unsigned int posy,
	const struct tsm_screen_attr *attr, tsm_age_t age, void *opaque
)
{
	struct term_draw_ctx *ctx = opaque;
	uint32_t cp = (len > 0 && ch) ? ch[0] : ' ';
	char utf[4];
	size_t ulen;

	(void)con;
	(void)id;
	(void)width;
	(void)attr;
	(void)age;
	if (!ctx || posy >= ctx->rows || posx >= ctx->cols)
		return 0;
	ulen = encode_utf8(cp, utf);
	if (ctx->row_len[posy] + ulen < sizeof(ctx->grid[posy]) - 1) {
		memcpy(ctx->grid[posy] + ctx->row_len[posy], utf, ulen);
		ctx->row_len[posy] += (unsigned int)ulen;
		ctx->grid[posy][ctx->row_len[posy]] = '\0';
	}
	if (cp != ' ' && cp != 0 && posy > ctx->last_row)
		ctx->last_row = posy;
	return 0;
}

static void term_refresh_label(struct term_state *st)
{
	struct term_draw_ctx *ctx;
	unsigned int cy;
	size_t pos = 0;

	if (!st || !st->label || !st->screen)
		return;
	ctx = calloc(1, sizeof(*ctx));
	if (!ctx)
		return;
	ctx->rows = TERM_ROWS;
	ctx->cols = TERM_COLS;
	(void)tsm_screen_draw(st->screen, term_draw_cell_cb, ctx);
	cy = tsm_screen_get_cursor_y(st->screen);
	if (cy >= TERM_ROWS)
		cy = TERM_ROWS - 1;
	if (cy > ctx->last_row)
		ctx->last_row = cy;
	for (unsigned int r = 0; r <= ctx->last_row && r < TERM_ROWS; r++) {
		unsigned int len = ctx->row_len[r];

		while (len > 0 && ctx->grid[r][len - 1] == ' ')
			len--;
		if (pos + len + 2 >= st->render_cap)
			break;
		if (len > 0) {
			memcpy(st->render_buf + pos, ctx->grid[r], len);
			pos += len;
		}
		if (r < ctx->last_row)
			st->render_buf[pos++] = '\n';
	}
	st->render_buf[pos] = '\0';
	free(ctx);
	lv_label_set_text(st->label, pos ? st->render_buf : "$ ");
	if (st->host && st->host->request_redraw)
		st->host->request_redraw(st->host->ctx);
}

static int term_start_shell(struct term_state *st)
{
	int mfd = -1, sfd = -1, flags;
	struct winsize ws = {.ws_row = TERM_ROWS, .ws_col = TERM_COLS};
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
		char *argv[] = {"/bin/sh", NULL};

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
	char chunk[1024];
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
		term_refresh_label(st);
}

static void term_widget_deleted(lv_event_t *e)
{
	struct term_state *st = lv_event_get_user_data(e);

	if (st)
		st->label = NULL;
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
	lv_obj_set_scroll_dir(box, LV_DIR_VER);
	st->label = lv_label_create(box);
	if (st->label) {
		const lv_font_t *mono = aux_lv_font_mono_px(st->font_px);

		lv_obj_set_width(st->label, LV_PCT(100));
		lv_label_set_long_mode(st->label, LV_LABEL_LONG_WRAP);
		if (mono)
			lv_obj_set_style_text_font(st->label, mono, 0);
		lv_obj_add_event_cb(st->label, term_widget_deleted,
				    LV_EVENT_DELETE, st);
		term_refresh_label(st);
	}
	if (!st->timer)
		st->timer = lv_timer_create(term_poll_cb, 30, st);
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
	term_refresh_label(st);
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
	term_refresh_label(st);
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
	if (st->label) {
		const lv_font_t *mono = aux_lv_font_mono_px(st->font_px);

		if (mono)
			lv_obj_set_style_text_font(st->label, mono, 0);
	}
	if (st->host && st->host->request_redraw)
		st->host->request_redraw(st->host->ctx);
	result->value = ipcbus_value_int(st->font_px);
	return result->value ? 0 : -1;
}

static const script_api term_apis[] = {
	{"term.write", "s", '0', term_write},
	{"term.send_byte", "i", '0', term_send_byte},
	{"term.clear", "", '0', term_clear},
	{"term.scroll", "i", '0', term_scroll},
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
	free(st->render_buf);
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
	st->host = host;
	st->master_fd = -1;
	st->font_px = 14;
	st->render_cap = TERM_ROWS * (TERM_COLS * 4 + 2) + 16;
	st->render_buf = calloc(1, st->render_cap);
	if (!st->render_buf ||
	    tsm_screen_new(&st->screen, NULL, NULL) < 0 ||
	    tsm_screen_resize(st->screen, TERM_COLS, TERM_ROWS) < 0 ||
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
