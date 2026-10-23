/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_I18N_H
#define AUXILIARYOS_GUI_I18N_H

#include<libintl.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

struct shell_prefs;

#define GUI_I18N_LOCALE_MAX 16U
#define GUI_I18N_DEFAULT_LOCALE "en"
#define GUI_I18N_POLL_INTERVAL_MS 250

/*
 * Each program translates its own text with gettext, from its own domain's
 * catalog, /usr/share/locale/LANG/LC_MESSAGES/DOMAIN.mo, built from the po/
 * directory beside its sources.
 */
#define _(text) gettext(text)
/* Text to be found by xgettext where it is not translated yet, as in a table of labels. */
#define N_(text) (text)

typedef struct gui_i18n_locale_info{
	/* As preferences store it, "zh-CN"; gettext's name is "zh_CN". */
	const char*code;
	const char*name;
}gui_i18n_locale_info;

/* Names the program's text domain and takes the language the preferences hold. */
extern void gui_i18n_init(const char*domain);
extern void gui_i18n_init_from_prefs(const struct shell_prefs*prefs);
/* Switches LC_MESSAGES to locale; false when it was already the one in use. */
extern bool gui_i18n_set_locale(const char*locale);
extern const char*gui_i18n_get_locale(void);
extern bool gui_i18n_sync_prefs(const char*prefs_path);
extern size_t gui_i18n_locale_count(void);
extern const gui_i18n_locale_info*gui_i18n_locale_at(size_t index);
extern const char*gui_i18n_locale_label(const char*locale);

#endif
