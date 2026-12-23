/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.abootimg. */

#include <abootimg-image.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdlib.h>
#include <string.h>

#define ABOOT_ERROR_MAX 160U

struct aboot_context {
	abootimg_image image;
	bool loaded;
};

static void aboot_fini(void *opaque)
{
	struct aboot_context *context = opaque;

	if (!context)
		return;
	abootimg_image_free(&context->image);
	free(context);
}

static const char *map_text(const ipcbus_value *map, const char *key)
{
	return ipcbus_value_as_string(ipcbus_value_get(map, key), NULL);
}

/* A failed step answers with the message the C program shows. */
static int error_map(const char *error, ipcbus_value **out)
{
	const char *text = error[0] ? error : strerror(errno);
	ipcbus_value *map = ipcbus_value_map();

	if (!map || ipcbus_value_set(map, "error", ipcbus_value_string(text)) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	*out = map;
	return 0;
}

static int image_map(const abootimg_image *image, ipcbus_value **out)
{
	ipcbus_value *map = ipcbus_value_map();
	char summary[160] = { 0 };

	abootimg_summary(image, summary, sizeof(summary));
	if (!map ||
	    ipcbus_value_set(map, "summary", ipcbus_value_string(summary)) < 0 ||
	    ipcbus_value_set(map, "name", ipcbus_value_string(image->name)) < 0 ||
	    ipcbus_value_set(map, "cmdline", ipcbus_value_string(image->cmdline)) < 0 ||
	    ipcbus_value_set(map, "header_version", ipcbus_value_int(image->header_version)) < 0 ||
	    ipcbus_value_set(map, "page_size", ipcbus_value_int(image->page_size)) < 0 ||
	    ipcbus_value_set(map, "bytes", ipcbus_value_int((int64_t)abootimg_total_size(image))) < 0 ||
	    ipcbus_value_set(map, "dtbo_size", ipcbus_value_int((int64_t)image->recovery_dtbo.size)) < 0 ||
	    ipcbus_value_set(map, "dtb_size", ipcbus_value_int((int64_t)image->dtb.size)) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	*out = map;
	return 0;
}

static int aboot_open(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const char *path;
	struct aboot_context *context = script_app_data(s);
	abootimg_image image;
	char error[ABOOT_ERROR_MAX] = { 0 };

	if (!context || count != 1 ||
	    !(path = ipcbus_value_as_string(args[0].value, NULL)) || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	abootimg_image_init(&image);
	if (abootimg_image_load_file(path, &image, error, sizeof(error)) < 0)
		return error_map(error, &result->value);
	if (image_map(&image, &result->value) < 0) {
		abootimg_image_free(&image);
		return -1;
	}
	abootimg_image_free(&context->image);
	context->image = image;
	context->loaded = true;
	return 0;
}

static int aboot_reset(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	struct aboot_context *context = script_app_data(s);

	(void)args;
	(void)result;
	if (!context || count) {
		errno = EINVAL;
		return -1;
	}
	abootimg_image_free(&context->image);
	abootimg_image_init(&context->image);
	context->loaded = false;
	return 0;
}

static int aboot_create(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const ipcbus_value *config;
	const char *path, *name, *cmdline;
	const char *sections[5];
	int64_t version, page;
	struct aboot_context *context = script_app_data(s);
	abootimg_image *image;
	char error[ABOOT_ERROR_MAX] = { 0 };

	if (!context || count != 1 || ipcbus_value_type(args[0].value) != IPCBUS_TYPE_MAP) {
		errno = EINVAL;
		return -1;
	}
	config = args[0].value;
	path = map_text(config, "path");
	name = map_text(config, "name");
	cmdline = map_text(config, "cmdline");
	if (!path || !path[0] || !name || !cmdline ||
	    !ipcbus_value_as_int(ipcbus_value_get(config, "header_version"), &version) ||
	    !ipcbus_value_as_int(ipcbus_value_get(config, "page_size"), &page) ||
	    version < 0 || version > ABOOTIMG_VERSION_MAX || page < 0 || page > ABOOTIMG_PAGE_MAX) {
		errno = EINVAL;
		return -1;
	}
	sections[0] = map_text(config, "kernel");
	sections[1] = map_text(config, "initrd");
	sections[2] = map_text(config, "second");
	sections[3] = map_text(config, "dtbo");
	sections[4] = map_text(config, "dtb");
	/* As the C program: sections without a path keep what was loaded. */
	image = &context->image;
	if (strnlen(name, sizeof(image->name)) >= sizeof(image->name) ||
	    strnlen(cmdline, sizeof(image->cmdline)) >= sizeof(image->cmdline))
		return error_map("Name or command line is too long", &result->value);
	if (abootimg_image_update_sections(image, sections[0], sections[1], sections[2],
			sections[3], sections[4], error, sizeof(error)) < 0)
		return error_map(error, &result->value);
	image->header_version = (uint32_t)version;
	image->page_size = (uint32_t)page;
	strlcpy(image->name, name, sizeof(image->name));
	strlcpy(image->cmdline, cmdline, sizeof(image->cmdline));
	if (abootimg_image_save_file(path, image, error, sizeof(error)) < 0)
		return error_map(error, &result->value);
	context->loaded = true;
	return image_map(image, &result->value);
}

static int aboot_extract(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const ipcbus_value *config;
	struct aboot_context *context = script_app_data(s);
	const char *path;
	const char *paths[5];
	const char *names[] = { "zImage", "initrd.img", "stage2.img", "dtbo.img", "dtb.img" };
	const abootimg_section *sections[5];
	char defaults[5][4096];
	char error[ABOOT_ERROR_MAX] = { 0 };
	int failed = 0;

	if (!context || !context->loaded || count != 1 ||
	    ipcbus_value_type(args[0].value) != IPCBUS_TYPE_MAP) {
		errno = EINVAL;
		return -1;
	}
	config = args[0].value;
	path = map_text(config, "path");
	paths[0] = map_text(config, "kernel");
	paths[1] = map_text(config, "initrd");
	paths[2] = map_text(config, "second");
	paths[3] = map_text(config, "dtbo");
	paths[4] = map_text(config, "dtb");
	sections[0] = &context->image.kernel;
	sections[1] = &context->image.ramdisk;
	sections[2] = &context->image.second;
	sections[3] = &context->image.recovery_dtbo;
	sections[4] = &context->image.dtb;
	/* Default names go next to the image the path field names now. */
	for (size_t index = 0; index < 5 && !failed; index++) {
		if ((paths[index] && paths[index][0]) || !sections[index]->size)
			continue;
		if (abootimg_extract_path(path ? path : "", names[index], defaults[index],
				sizeof(defaults[index])) < 0)
			failed = 1;
		paths[index] = defaults[index];
	}
	if (!failed && abootimg_image_extract(&context->image, paths[0], paths[1], paths[2],
			paths[3], paths[4], error, sizeof(error)) < 0)
		failed = 1;
	result->value = ipcbus_value_string(!failed ? "" : error[0] ? error : strerror(errno));
	return result->value ? 0 : -1;
}

static const script_api aboot_apis[] = {
	{"aboot.open", "s", 'v', aboot_open},
	{"aboot.reset", "", '-', aboot_reset},
	{"aboot.create", "v", 'v', aboot_create},
	{"aboot.extract", "v", 'v', aboot_extract},
};

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct aboot_context *context;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	context = calloc(1, sizeof(*context));
	if (!context)
		return -1;
	abootimg_image_init(&context->image);
	if (host->register_apis(host->ctx, aboot_apis,
			sizeof(aboot_apis) / sizeof(*aboot_apis), context) < 0) {
		int saved = errno;

		aboot_fini(context);
		errno = saved;
		return -1;
	}
	if (fini_out)
		*fini_out = aboot_fini;
	if (opaque_out)
		*opaque_out = context;
	return 0;
}
