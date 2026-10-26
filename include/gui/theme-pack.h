/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_THEME_PACK_H
#define AUXILIARYOS_GUI_THEME_PACK_H

#include<gui/css.h>
#include<gui/shell-prefs.h>
#include<gui/theme.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define AUX_THEME_PACK_ID_MAX 64U
#define AUX_THEME_PACK_NAME_MAX 128U
#define AUX_THEME_PACK_PATH_MAX 256U
#define AUX_THEME_PACK_ICON_MAX 64U
#define AUX_THEME_PACK_MAX 64U

typedef struct aux_theme_pack aux_theme_pack;

typedef struct aux_theme_pack_info{
	char id[AUX_THEME_PACK_ID_MAX];
	char name[AUX_THEME_PACK_NAME_MAX];
	char path[AUX_THEME_PACK_PATH_MAX];
	char icon_theme[AUX_THEME_PACK_ICON_MAX];
	shell_prefs_theme appearance;
	uint32_t small_font_px,normal_font_px,large_font_px;
	bool builtin,user,icons;
}aux_theme_pack_info;

/* The default roots are /usr/share/lvgl/themes and $HOME/.local/share/lvgl/themes. */
extern int aux_theme_pack_list(
	aux_theme_pack_info*packs,size_t capacity,size_t*count
);
/* Explicit roots for tests; NULL or empty skips that root. */
extern int aux_theme_pack_list_roots(
	const char*system_root,const char*user_root,
	aux_theme_pack_info*packs,size_t capacity,size_t*count
);
extern bool aux_theme_pack_id_valid(const char*id);

extern aux_theme_pack*aux_theme_pack_load(const char*id);
extern aux_theme_pack*aux_theme_pack_load_roots(
	const char*id,const char*system_root,const char*user_root
);
extern aux_theme_pack*aux_theme_pack_retain(aux_theme_pack*pack);
extern void aux_theme_pack_release(aux_theme_pack*pack);

extern const char*aux_theme_pack_id(const aux_theme_pack*pack);
extern const char*aux_theme_pack_name(const aux_theme_pack*pack);
extern const char*aux_theme_pack_path(const aux_theme_pack*pack);
extern shell_prefs_theme aux_theme_pack_appearance(const aux_theme_pack*pack);
extern lv_color_t aux_theme_pack_accent(const aux_theme_pack*pack);
extern bool aux_theme_pack_mono(const aux_theme_pack*pack);
extern uint32_t aux_theme_pack_font_px(const aux_theme_pack*pack,int size);
extern const aux_css_sheet*aux_theme_pack_sheet(const aux_theme_pack*pack);
extern const char*aux_theme_pack_token(const aux_theme_pack*pack,const char*name);
extern int aux_theme_pack_color(
	const aux_theme_pack*pack,const char*name,lv_color_t*color
);
extern int aux_theme_pack_gui_theme(const aux_theme_pack*pack,gui_theme*theme);

#endif
