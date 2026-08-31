/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_I18N_H
#define AUXILIARYOS_GUI_I18N_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

struct shell_prefs;

#define GUI_I18N_LOCALE_MAX 16U
#define GUI_I18N_DEFAULT_LOCALE "en"
#define GUI_I18N_POLL_INTERVAL_MS 250

typedef struct gui_i18n_locale_info{
	const char*code;
	const char*name;
}gui_i18n_locale_info;

extern void gui_i18n_init_from_prefs(const struct shell_prefs*prefs);
extern bool gui_i18n_set_locale(const char*locale);
extern const char*gui_i18n_get_locale(void);
extern const char*gui_i18n_tr(const char*msgid);
extern bool gui_i18n_sync_prefs(const char*prefs_path);
extern size_t gui_i18n_locale_count(void);
extern const gui_i18n_locale_info*gui_i18n_locale_at(size_t index);
extern const char*gui_i18n_locale_label(const char*locale);

#endif
