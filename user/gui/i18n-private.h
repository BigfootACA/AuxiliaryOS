/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_I18N_PRIVATE_H
#define AUXILIARYOS_GUI_I18N_PRIVATE_H

#include<gui/i18n.h>
#include<stdint.h>

typedef struct gui_i18n_message{
	const char*id;
	const char*en;
	const char*zh;
}gui_i18n_message;

extern const gui_i18n_message*gui_i18n_catalog_entries;
extern const size_t gui_i18n_catalog_count;
extern const gui_i18n_locale_info*gui_i18n_supported_locales;
extern const size_t gui_i18n_supported_locale_count;

#endif
