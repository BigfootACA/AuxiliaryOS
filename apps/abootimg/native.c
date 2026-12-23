/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.abootimg. */

#include <abootimg-image.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define ABOOT_ERROR_MAX 256U
#define ABOOT_PATH_MAX 4096U

struct aboot_context {
	abootimg_image image;
	char path[ABOOT_PATH_MAX];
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

static int image_map(const abootimg_image *image, const char *summary,
	ipcbus_value **out)
{
	ipcbus_value *map = ipcbus_value_map();

	if (!map ||
	    ipcbus_value_set(map, "summary", ipcbus_value_string(summary ? summary : "")) < 0 ||
	    ipcbus_value_set(map, "name", ipcbus_value_string(image->name)) < 0 ||
	    ipcbus_value_set(map, "cmdline", ipcbus_value_string(image->cmdline)) < 0 ||
	    ipcbus_value_set(map, "header_version", ipcbus_value_int(image->header_version)) < 0 ||
	    ipcbus_value_set(map, "page_size", ipcbus_value_int(image->page_size)) < 0 ||
	    ipcbus_value_set(map, "kernel_size", ipcbus_value_int((int64_t)image->kernel.size)) < 0 ||
	    ipcbus_value_set(map, "ramdisk_size", ipcbus_value_int((int64_t)image->ramdisk.size)) < 0 ||
	    ipcbus_value_set(map, "second_size", ipcbus_value_int((int64_t)image->second.size)) < 0 ||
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
	char summary[512] = { 0 };

	(void)s;
	if (!context) {
		errno = EINVAL;
		return -1;
	}
	if (count != 1 || !(path = ipcbus_value_as_string(args[0].value, NULL)) || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	abootimg_image_init(&image);
	if (abootimg_image_load_file(path, &image, error, sizeof(error)) < 0)
		return -1;
	abootimg_summary(&image, summary, sizeof(summary));
	if (image_map(&image, summary, &result->value) < 0) {
		abootimg_image_free(&image);
		return -1;
	}
	abootimg_image_free(&context->image);
	context->image = image;
	context->loaded = true;
	strlcpy(context->path, path, sizeof(context->path));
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
	context->path[0] = 0;
	context->loaded = false;
	return 0;
}

static int aboot_inspect(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const char *path;
	abootimg_image image;
	char error[ABOOT_ERROR_MAX] = { 0 };
	char summary[512] = { 0 };

	(void)s;
	if (count != 1 || !(path = ipcbus_value_as_string(args[0].value, NULL)) || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	abootimg_image_init(&image);
	if (abootimg_image_load_file(path, &image, error, sizeof(error)) < 0)
		return -1;
	abootimg_summary(&image, summary, sizeof(summary));
	abootimg_image_free(&image);
	result->value = ipcbus_value_string(summary);
	return result->value ? 0 : -1;
}

static int aboot_create(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const ipcbus_value *config;
	const char *path, *name, *cmdline;
	const char *sections[5];
	int64_t version, page;
	struct aboot_context *context = script_app_data(s);
	abootimg_image fresh;
	abootimg_image *image;
	char error[ABOOT_ERROR_MAX] = { 0 };
	char summary[512] = { 0 };

	(void)s;
	if (!context) {
		errno = EINVAL;
		return -1;
	}
	if (count != 1 || ipcbus_value_type(args[0].value) != IPCBUS_TYPE_MAP) {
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
	if (context->loaded)
		image = &context->image;
	else {
		abootimg_image_init(&fresh);
		image = &fresh;
	}
	image->header_version = (uint32_t)version;
	image->page_size = (uint32_t)page;
	if (strnlen(name, sizeof(image->name)) >= sizeof(image->name) ||
	    strnlen(cmdline, sizeof(image->cmdline)) >= sizeof(image->cmdline)) {
		if (!context->loaded)
			abootimg_image_free(image);
		errno = ENAMETOOLONG;
		return -1;
	}
	strlcpy(image->name, name, sizeof(image->name));
	strlcpy(image->cmdline, cmdline, sizeof(image->cmdline));
	if (abootimg_image_update_sections(image, sections[0], sections[1], sections[2],
		sections[3], sections[4], error, sizeof(error)) < 0 ||
	    abootimg_image_save_file(path, image, error, sizeof(error)) < 0) {
		if (!context->loaded)
			abootimg_image_free(image);
		return -1;
	}
	if (!context->loaded) {
		context->image = fresh;
		context->loaded = true;
	}
	strlcpy(context->path, path, sizeof(context->path));
	abootimg_summary(&context->image, summary, sizeof(summary));
	result->value = ipcbus_value_string(summary);
	return result->value ? 0 : -1;
}

static int aboot_extract(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const ipcbus_value *config;
	struct aboot_context *context = script_app_data(s);
	const char *path;
	const char *paths[5];
	const char *names[] = { "zImage", "initrd.img", "stage2.img", "dtbo.img", "dtb.img" };
	char defaults[5][4096];
	char error[ABOOT_ERROR_MAX] = { 0 };

	(void)s;
	(void)result;
	if (!context || !context->loaded) {
		errno = ENOENT;
		return -1;
	}
	if (count != 1 || ipcbus_value_type(args[0].value) != IPCBUS_TYPE_MAP) {
		errno = EINVAL;
		return -1;
	}
	config = args[0].value;
	path = map_text(config, "path");
	if ((!path || !path[0]) && !context->path[0]) {
		errno = EINVAL;
		return -1;
	}
	paths[0] = map_text(config, "kernel");
	paths[1] = map_text(config, "initrd");
	paths[2] = map_text(config, "second");
	paths[3] = map_text(config, "dtbo");
	paths[4] = map_text(config, "dtb");
	for (size_t index = 0; index < 5; index++) {
		if (paths[index] && paths[index][0])
			continue;
		if (!((index == 0 && context->image.kernel.size) ||
		      (index == 1 && context->image.ramdisk.size) ||
		      (index == 2 && context->image.second.size) ||
		      (index == 3 && context->image.recovery_dtbo.size) ||
		      (index == 4 && context->image.dtb.size)))
			continue;
		if (abootimg_extract_path(context->path, names[index], defaults[index], sizeof(defaults[index])) < 0) {
			return -1;
		}
		paths[index] = defaults[index];
	}
	if (abootimg_image_extract(&context->image, paths[0], paths[1], paths[2], paths[3], paths[4],
		error, sizeof(error)) < 0) {
		return -1;
	}
	return 0;
}

static int aboot_unpack(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const char *path, *dir;
	char output[5][4096];
	ipcbus_value *config;
	int rc;

	(void)s;
	(void)result;
	if (count != 2 || !(path = ipcbus_value_as_string(args[0].value, NULL)) ||
	    !(dir = ipcbus_value_as_string(args[1].value, NULL)) || !path[0] || !dir[0]) {
		errno = EINVAL;
		return -1;
	}
	config = ipcbus_value_map();
	if (!config || ipcbus_value_set(config, "path", ipcbus_value_string(path)) < 0) {
		ipcbus_value_free(config);
		errno = ENOMEM;
		return -1;
	}
	for (size_t index = 0; index < 5; index++) {
		const char *names[] = { "kernel", "ramdisk", "second", "recovery_dtbo", "dtb" };
		snprintf(output[index], sizeof(output[index]), "%s/%s", dir, names[index]);
		if (ipcbus_value_set(config, names[index], ipcbus_value_string(output[index])) < 0) {
			ipcbus_value_free(config);
			errno = ENOMEM;
			return -1;
		}
	}
	{
		script_value value = { .value = config };
		rc = aboot_extract(s, &value, 1, result);
		ipcbus_value_free(config);
		result->value = NULL;
	}
	return rc;
}

static int aboot_modern_unpack(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const char *path, *dir;
	int rc;

	(void)s;
	(void)result;
	if (count != 2 ||
	    !(path = ipcbus_value_as_string(args[0].value, NULL)) ||
	    !(dir = ipcbus_value_as_string(args[1].value, NULL)) ||
	    !path[0] || !dir[0]) {
		errno = EINVAL;
		return -1;
	}
	rc = abootimg_modern_unpack(path, dir);
	if (rc) {
		errno = rc;
		return -1;
	}
	return 0;
}

static int aboot_modern_repack(struct script *s, script_value *args,
	size_t count, script_value *result)
{
	const char *dir, *path;
	int rc;

	(void)s;
	(void)result;
	if (count != 2 ||
	    !(dir = ipcbus_value_as_string(args[0].value, NULL)) ||
	    !(path = ipcbus_value_as_string(args[1].value, NULL)) ||
	    !dir[0] || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	rc = abootimg_modern_repack(dir, path);
	if (rc) {
		errno = rc;
		return -1;
	}
	return 0;
}

static const script_api aboot_apis[] = {
	{"aboot.open", "s", 'v', aboot_open},
	{"aboot.reset", "", '-', aboot_reset},
	{"aboot.inspect", "s", 'v', aboot_inspect},
	{"aboot.create", "v", 'v', aboot_create},
	{"aboot.extract", "v", '-', aboot_extract},
	{"aboot.unpack", "ss", '-', aboot_unpack},
	{"aboot.modern_unpack", "ss", '-', aboot_modern_unpack},
	{"aboot.modern_repack", "ss", '-', aboot_modern_repack},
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
