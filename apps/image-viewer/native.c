/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Native extension library for org.auxiliaryos.image-viewer.
 * Registers the custom <aux_image_view/> LVGL XML widget and decodes
 * PNG/JPEG/BMP/WebP/GIF/SVG via libgui's gui_image_load().
 */

#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/image.h>
#include <ipcbus.h>
#include <lvgl.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct imgv_state {
	struct aux_app_native_host host;
	lv_obj_t *img_obj;
	gui_image img;
	lv_image_dsc_t dsc;
	bool has_img;
	int zoom_pct;
	int angle_deg;
};

static void imgv_apply(struct imgv_state *st)
{
	if (!st || !st->img_obj || !st->has_img)
		return;
	lv_image_set_src(st->img_obj, &st->dsc);
	lv_image_set_scale(st->img_obj, (uint32_t)(st->zoom_pct * 256 / 100));
	lv_image_set_rotation(st->img_obj, st->angle_deg * 10);
	lv_obj_center(st->img_obj);
	if (st->host.request_redraw)
		st->host.request_redraw(st->host.ctx);
}

static void imgv_widget_deleted(lv_event_t *e)
{
	struct imgv_state *st = lv_event_get_user_data(e);

	if (st)
		st->img_obj = NULL;
}

static lv_obj_t *imgv_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct imgv_state *st = opaque;
	lv_obj_t *box;

	(void)tag;
	box = lv_obj_create(parent);
	if (!box)
		return NULL;
	lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(box, 0, 0);
	lv_obj_set_style_pad_all(box, 0, 0);
	st->img_obj = lv_image_create(box);
	if (st->img_obj) {
		lv_obj_center(st->img_obj);
		lv_obj_add_event_cb(st->img_obj, imgv_widget_deleted,
				    LV_EVENT_DELETE, st);
		if (st->has_img)
			imgv_apply(st);
	}
	return box;
}

static int imgv_open(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct imgv_state *st = script_call_data(s);
	const char *path;
	gui_image next = {0};
	ipcbus_value *map;

	(void)count;
	if (!st) {
		errno = EINVAL;
		return -1;
	}
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	if (gui_image_load(path, 512U, &next) < 0)
		return -1;
	if (st->has_img) {
		if (st->img_obj)
			lv_image_set_src(st->img_obj, NULL);
		free(st->img.pixels);
		memset(&st->img, 0, sizeof(st->img));
		st->has_img = false;
	}
	st->img = next;
	st->dsc = (lv_image_dsc_t) {
		.header = {
			.magic = LV_IMAGE_HEADER_MAGIC,
			.cf = LV_COLOR_FORMAT_ARGB8888,
			.w = st->img.width,
			.h = st->img.height,
			.stride = (uint32_t)st->img.stride,
		},
		.data_size = (uint32_t)st->img.size,
		.data = (const uint8_t *)st->img.pixels,
	};
	st->has_img = true;
	imgv_apply(st);
	map = ipcbus_value_map();
	if (!map) {
		errno = ENOMEM;
		return -1;
	}
	(void)ipcbus_value_set(map, "width", ipcbus_value_int(st->img.width));
	(void)ipcbus_value_set(map, "height", ipcbus_value_int(st->img.height));
	result->value = map;
	return 0;
}

static int imgv_transform(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct imgv_state *st = script_call_data(s);
	int64_t zoom = 100, deg = 0;

	(void)count;
	(void)result;
	if (!st) {
		errno = EINVAL;
		return -1;
	}
	(void)ipcbus_value_as_int(args[0].value, &zoom);
	(void)ipcbus_value_as_int(args[1].value, &deg);
	st->zoom_pct = (int)(zoom < 25 ? 25 : (zoom > 400 ? 400 : zoom));
	st->angle_deg = (int)(deg % 360);
	imgv_apply(st);
	return 0;
}

static int imgv_take_open(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	FILE *f;
	char buf[512] = {0};
	size_t n;

	(void)s;
	(void)args;
	(void)count;
	f = fopen("/tmp/.aux-open-path", "r");
	if (f) {
		n = fread(buf, 1, sizeof(buf) - 1, f);
		fclose(f);
		while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
			buf[--n] = '\0';
		(void)unlink("/tmp/.aux-open-path");
	}
	result->value = ipcbus_value_string(buf);
	return result->value ? 0 : -1;
}

static const script_api imgv_apis[] = {
	{"imgv.open", "s", 'v', imgv_open},
	{"imgv.transform", "ii", '-', imgv_transform},
	{"imgv.take_open", "", 's', imgv_take_open},
};

static void imgv_fini(void *opaque)
{
	struct imgv_state *st = opaque;

	if (!st)
		return;
	if (st->has_img)
		free(st->img.pixels);
	free(st);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct imgv_state *st;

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
	st->zoom_pct = 100;
	if (host->register_widget(host->ctx, "aux_image_view",
				  imgv_create_widget, st) < 0 ||
	    host->register_apis(host->ctx, imgv_apis,
				sizeof(imgv_apis) / sizeof(*imgv_apis),
				st) < 0) {
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = imgv_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
