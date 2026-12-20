/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Native extension library for org.auxiliaryos.terminal.
 * Registers <aux_terminal/> custom LVGL widget backed by a real PTY
 * spawning /bin/sh and a non-blocking LVGL poll timer.
 */

#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-fonts.h>
#include <ipcbus.h>
#include <lvgl.h>
#include <pty.h>
#include <script/script.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define TERM_BUF_CAP 16384U

struct term_state {
	struct aux_app_native_host host;
	lv_obj_t *label;
	lv_timer_t *timer;
	int pty_fd;
	pid_t child;
	char buf[TERM_BUF_CAP];
	size_t used;
};

static void term_append_clean(struct term_state *st, const char *data, size_t n)
{
	bool in_esc = false;

	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)data[i];

		if (in_esc) {
			if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
				in_esc = false;
			continue;
		}
		if (c == 0x1b) {
			in_esc = true;
			continue;
		}
		if (c == '\r')
			continue;
		if (c == '\b' || c == 0x7f) {
			if (st->used > 0)
				st->used--;
			continue;
		}
		if (c != '\n' && c != '\t' && c < 0x20)
			continue;
		if (st->used + 2 >= TERM_BUF_CAP) {
			size_t drop = TERM_BUF_CAP / 4;

			memmove(st->buf, st->buf + drop, st->used - drop);
			st->used -= drop;
		}
		st->buf[st->used++] = (char)c;
	}
	st->buf[st->used] = '\0';
}

static void term_poll_cb(lv_timer_t *t)
{
	struct term_state *st = lv_timer_get_user_data(t);
	char chunk[1024];
	ssize_t n;
	bool dirty = false;

	if (!st || st->pty_fd < 0)
		return;
	while ((n = read(st->pty_fd, chunk, sizeof(chunk))) > 0) {
		term_append_clean(st, chunk, (size_t)n);
		dirty = true;
	}
	if (dirty && st->label) {
		lv_label_set_text(st->label, st->buf);
		lv_obj_scroll_to_y(lv_obj_get_parent(st->label),
				   LV_COORD_MAX, LV_ANIM_OFF);
		if (st->host.request_redraw)
			st->host.request_redraw(st->host.ctx);
	}
}

static void term_start_shell(struct term_state *st)
{
	int master = -1, slave = -1;
	struct winsize ws = {.ws_row = 24, .ws_col = 80};
	pid_t pid;

	if (st->pty_fd >= 0)
		return;
	if (openpty(&master, &slave, NULL, NULL, &ws) < 0)
		return;
	pid = fork();
	if (pid < 0) {
		close(master);
		close(slave);
		return;
	}
	if (pid == 0) {
		char *const argv[] = {"/bin/sh", NULL};

		close(master);
		(void)setsid();
		(void)ioctl(slave, TIOCSCTTY, 0);
		(void)dup2(slave, 0);
		(void)dup2(slave, 1);
		(void)dup2(slave, 2);
		if (slave > 2)
			close(slave);
		setenv("TERM", "xterm-256color", 1);
		execv("/bin/sh", argv);
		_exit(127);
	}
	close(slave);
	(void)fcntl(master, F_SETFL, O_NONBLOCK);
	(void)fcntl(master, F_SETFD, FD_CLOEXEC);
	st->pty_fd = master;
	st->child = pid;
}

static void term_widget_deleted(lv_event_t *e)
{
	struct term_state *st = lv_event_get_user_data(e);

	if (!st)
		return;
	if (st->timer) {
		lv_timer_delete(st->timer);
		st->timer = NULL;
	}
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
	lv_obj_set_style_pad_all(box, 6, 0);
	lv_obj_set_style_border_width(box, 0, 0);
	lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
	lv_obj_set_scroll_dir(box, LV_DIR_VER);
	st->label = lv_label_create(box);
	if (st->label) {
		const lv_font_t *mono = aux_lv_font_mono_px(14);

		lv_obj_set_width(st->label, LV_PCT(100));
		lv_label_set_long_mode(st->label, LV_LABEL_LONG_WRAP);
		if (mono)
			lv_obj_set_style_text_font(st->label, mono, 0);
		lv_label_set_text(st->label, st->used ? st->buf : "$ ");
		lv_obj_add_event_cb(st->label, term_widget_deleted,
				    LV_EVENT_DELETE, st);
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
	if (!st || st->pty_fd < 0) {
		errno = ENODEV;
		return -1;
	}
	text = ipcbus_value_as_string(args[0].value, &len);
	if (!text) {
		errno = EINVAL;
		return -1;
	}
	return write(st->pty_fd, text, len) < 0 ? -1 : 0;
}

static int term_write_byte(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(s);
	int64_t code = 0;
	unsigned char b;

	(void)count;
	(void)result;
	if (!st || st->pty_fd < 0 ||
	    !ipcbus_value_as_int(args[0].value, &code)) {
		errno = EINVAL;
		return -1;
	}
	b = (unsigned char)code;
	return write(st->pty_fd, &b, 1) < 0 ? -1 : 0;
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
	if (st) {
		st->used = 0;
		st->buf[0] = '\0';
		if (st->label)
			lv_label_set_text(st->label, "");
		if (st->host.request_redraw)
			st->host.request_redraw(st->host.ctx);
	}
	return 0;
}

static const script_api term_apis[] = {
	{"term.write", "s", '-', term_write},
	{"term.write_byte", "i", '-', term_write_byte},
	{"term.clear", "", '-', term_clear},
};

static void term_fini(void *opaque)
{
	struct term_state *st = opaque;

	if (!st)
		return;
	if (st->timer)
		lv_timer_delete(st->timer);
	if (st->pty_fd >= 0)
		close(st->pty_fd);
	if (st->child > 0) {
		(void)kill(st->child, SIGHUP);
		(void)waitpid(st->child, NULL, WNOHANG);
	}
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
	st->pty_fd = -1;
	if (host->register_widget(host->ctx, "aux_terminal",
				  term_create_widget, st) < 0 ||
	    host->register_apis(host->ctx, term_apis,
				sizeof(term_apis) / sizeof(*term_apis),
				st) < 0) {
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = term_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
