/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/i18n.h>
#include<gui/shell-prefs.h>
#include<locale.h>
#include<string.h>

/* Empty until the first language is set, so that one always reaches setlocale. */
static char gui_i18n_locale[GUI_I18N_LOCALE_MAX];

static const gui_i18n_locale_info gui_i18n_locales[]={
	{"en","English"},
	{"zh-CN","简体中文"},
	{"zh-TW","繁體中文"},
};

void gui_i18n_init(const char*domain){
	shell_prefs prefs;
	if(domain)(void)textdomain(domain);
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
}

void gui_i18n_init_from_prefs(const shell_prefs*prefs){
	if(!prefs)return;
	(void)gui_i18n_set_locale(prefs->language);
}

bool gui_i18n_set_locale(const char*locale){
	const char*next=locale&&locale[0]?locale:GUI_I18N_DEFAULT_LOCALE;
	char name[GUI_I18N_LOCALE_MAX];
	if(!strcmp(gui_i18n_locale,next))return false;
	strlcpy(gui_i18n_locale,next,sizeof(gui_i18n_locale));
	/* Preferences say zh-CN as BCP 47 does; gettext looks for zh_CN. */
	strlcpy(name,gui_i18n_locale,sizeof(name));
	for(char*at=name;*at;at++)if(*at=='-')*at='_';
	(void)setlocale(LC_MESSAGES,name);
	return true;
}

const char*gui_i18n_get_locale(void){
	return gui_i18n_locale[0]?gui_i18n_locale:GUI_I18N_DEFAULT_LOCALE;
}

bool gui_i18n_sync_prefs(const char*prefs_path){
	shell_prefs prefs;
	shell_prefs_init(&prefs);
	if(shell_prefs_load(&prefs,prefs_path)<0)return false;
	return gui_i18n_set_locale(prefs.language);
}

size_t gui_i18n_locale_count(void){
	return sizeof(gui_i18n_locales)/sizeof(gui_i18n_locales[0]);
}

const gui_i18n_locale_info*gui_i18n_locale_at(size_t index){
	if(index>=gui_i18n_locale_count())return NULL;
	return &gui_i18n_locales[index];
}

const char*gui_i18n_locale_label(const char*locale){
	for(size_t index=0;index<gui_i18n_locale_count();index++)
		if(locale&&!strcmp(gui_i18n_locales[index].code,locale))
			return gui_i18n_locales[index].name;
	return locale?locale:GUI_I18N_DEFAULT_LOCALE;
}
