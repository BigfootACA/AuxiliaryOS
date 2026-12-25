/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "icons.h"
#include <string.h>

/* 24x24 ARGB8888 pixels, from icons.S */
extern const uint8_t shell_icon_terminal_map[],shell_icon_files_map[];
extern const uint8_t shell_icon_settings_map[],shell_icon_monitor_map[];
extern const uint8_t shell_icon_editor_map[],shell_icon_calc_map[];
extern const uint8_t shell_icon_image_map[];

static const lv_image_dsc_t shell_icon_terminal={
	.header={
		.magic=LV_IMAGE_HEADER_MAGIC,
		.cf=LV_COLOR_FORMAT_ARGB8888,
		.flags=LV_IMAGE_FLAGS_USER1,
		.w=24,
		.h=24,
		.stride=96,
		.reserved_2=0,
	},
	.data_size=2304U,
	.data=shell_icon_terminal_map,
};

static const lv_image_dsc_t shell_icon_files={
	.header={
		.magic=LV_IMAGE_HEADER_MAGIC,
		.cf=LV_COLOR_FORMAT_ARGB8888,
		.flags=LV_IMAGE_FLAGS_USER1,
		.w=24,
		.h=24,
		.stride=96,
		.reserved_2=0,
	},
	.data_size=2304U,
	.data=shell_icon_files_map,
};

static const lv_image_dsc_t shell_icon_settings={
	.header={
		.magic=LV_IMAGE_HEADER_MAGIC,
		.cf=LV_COLOR_FORMAT_ARGB8888,
		.flags=LV_IMAGE_FLAGS_USER1,
		.w=24,
		.h=24,
		.stride=96,
		.reserved_2=0,
	},
	.data_size=2304U,
	.data=shell_icon_settings_map,
};

static const lv_image_dsc_t shell_icon_monitor={
	.header={
		.magic=LV_IMAGE_HEADER_MAGIC,
		.cf=LV_COLOR_FORMAT_ARGB8888,
		.flags=LV_IMAGE_FLAGS_USER1,
		.w=24,
		.h=24,
		.stride=96,
		.reserved_2=0,
	},
	.data_size=2304U,
	.data=shell_icon_monitor_map,
};

static const lv_image_dsc_t shell_icon_editor={
	.header={
		.magic=LV_IMAGE_HEADER_MAGIC,
		.cf=LV_COLOR_FORMAT_ARGB8888,
		.flags=LV_IMAGE_FLAGS_USER1,
		.w=24,
		.h=24,
		.stride=96,
		.reserved_2=0,
	},
	.data_size=2304U,
	.data=shell_icon_editor_map,
};

static const lv_image_dsc_t shell_icon_calc={
	.header={
		.magic=LV_IMAGE_HEADER_MAGIC,
		.cf=LV_COLOR_FORMAT_ARGB8888,
		.flags=LV_IMAGE_FLAGS_USER1,
		.w=24,
		.h=24,
		.stride=96,
		.reserved_2=0,
	},
	.data_size=2304U,
	.data=shell_icon_calc_map,
};

static const lv_image_dsc_t shell_icon_image={
	.header={
		.magic=LV_IMAGE_HEADER_MAGIC,
		.cf=LV_COLOR_FORMAT_ARGB8888,
		.flags=LV_IMAGE_FLAGS_USER1,
		.w=24,
		.h=24,
		.stride=96,
		.reserved_2=0,
	},
	.data_size=2304U,
	.data=shell_icon_image_map,
};

const lv_image_dsc_t *shell_icon_for_name(const char *name){
	const char *key;
	if(!name||!name[0])return NULL;
	key=strrchr(name,'/');
	key=key?key+1:name;
	if(!strcmp(key,"terminal")||!strcmp(key,"utilities-terminal"))
		return &shell_icon_terminal;
	if(!strcmp(key,"file-manager")||!strcmp(key,"files")||
		!strcmp(key,"folder")||!strcmp(key,"system-file-manager"))
		return &shell_icon_files;
	if(!strcmp(key,"settings")||!strcmp(key,"preferences-system"))
		return &shell_icon_settings;
	if(!strcmp(key,"system-monitor")||!strcmp(key,"utilities-system-monitor"))
		return &shell_icon_monitor;
	if(!strcmp(key,"text-editor")||!strcmp(key,"accessories-text-editor"))
		return &shell_icon_editor;
	if(!strcmp(key,"calculator")||!strcmp(key,"accessories-calculator"))
		return &shell_icon_calc;
	if(!strcmp(key,"image-viewer")||!strcmp(key,"image-x-generic")||
		!strcmp(key,"applications-graphics"))return &shell_icon_image;
	return NULL;
}

const lv_image_dsc_t *shell_icon_for_program(const char *program){
	return shell_icon_for_name(program);
}

const lv_image_dsc_t *shell_icon_for_notification(
	const char *icon,const char *app_icon,const char *app
){
	const lv_image_dsc_t *result=shell_icon_for_name(icon);
	if(!result)result=shell_icon_for_name(app_icon);
	if(!result)result=shell_icon_for_name(app);
	return result;
}
