/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/i18n.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

int main(void){
	(void)gui_i18n_set_locale("en");
	check(!strcmp(gui_i18n_get_locale(),"en"),"English locale is selected");
	check(!strcmp(gui_i18n_tr("Files"),"Files"),"English reads the catalog's own text");
	check(gui_i18n_set_locale("zh-CN")&&!strcmp(gui_i18n_get_locale(),"zh-CN"),
		"Chinese locale change is reported");
	check(!strcmp(gui_i18n_tr("Files"),"文件"),"Chinese reads the translated catalog text");
	check(!gui_i18n_set_locale("zh-CN"),"selecting the current locale is stable");
	return failures?1:0;
}
