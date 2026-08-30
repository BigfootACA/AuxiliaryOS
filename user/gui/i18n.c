/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/i18n.h>
#include"i18n-private.h"
#include<gui/shell-prefs.h>
#include<string.h>

static char gui_i18n_locale[GUI_I18N_LOCALE_MAX]=GUI_I18N_DEFAULT_LOCALE;

static bool gui_i18n_uses_zh(const char*locale){
	if(!locale||!locale[0])return false;
	return locale[0]=='z'&&locale[1]=='h';
}

static const char*gui_i18n_pick(const gui_i18n_message*entry){
	if(!entry)return "";
	return gui_i18n_uses_zh(gui_i18n_locale)?entry->zh:entry->en;
}

void gui_i18n_init_from_prefs(const shell_prefs*prefs){
	if(!prefs)return;
	(void)gui_i18n_set_locale(prefs->language);
}

bool gui_i18n_set_locale(const char*locale){
	const char*next=locale&&locale[0]?locale:GUI_I18N_DEFAULT_LOCALE;
	if(!strcmp(gui_i18n_locale,next))return false;
	strncpy(gui_i18n_locale,next,sizeof(gui_i18n_locale)-1);
	gui_i18n_locale[sizeof(gui_i18n_locale)-1]=0;
	return true;
}

const char*gui_i18n_get_locale(void){
	return gui_i18n_locale;
}

const char*gui_i18n_tr(const char*msgid){
	size_t index;
	if(!msgid||!msgid[0])return "";
	for(index=0;index<gui_i18n_catalog_count;index++)
		if(!strcmp(gui_i18n_catalog_entries[index].id,msgid))
			return gui_i18n_pick(&gui_i18n_catalog_entries[index]);
	return msgid;
}

bool gui_i18n_sync_prefs(const char*prefs_path){
	shell_prefs prefs;
	shell_prefs_init(&prefs);
	if(shell_prefs_load(&prefs,prefs_path)<0)return false;
	return gui_i18n_set_locale(prefs.language);
}

size_t gui_i18n_locale_count(void){
	return gui_i18n_supported_locale_count;
}

const gui_i18n_locale_info*gui_i18n_locale_at(size_t index){
	if(index>=gui_i18n_supported_locale_count)return NULL;
	return &gui_i18n_supported_locales[index];
}

const char*gui_i18n_locale_label(const char*locale){
	size_t index;
	for(index=0;index<gui_i18n_supported_locale_count;index++)
		if(!strcmp(gui_i18n_supported_locales[index].code,locale))
			return gui_i18n_supported_locales[index].name;
	return locale?locale:GUI_I18N_DEFAULT_LOCALE;
}
