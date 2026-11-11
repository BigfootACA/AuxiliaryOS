/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"app-title.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

int user_app_title_load(
	user_app_title*title,const char*path,const char*locale
){
	gui_desktop_entry*entry;
	char*text;
	const char*name;
	if(!title||!path){errno=EINVAL;return -1;}
	if(!(entry=malloc(sizeof(*entry)))||
	   !(text=malloc(GUI_DESKTOP_ENTRY_NAME_MAX))){free(entry);return -1;}
	if(gui_desktop_entry_load(entry,path)<0){
		free(entry),free(text);
		errno=EINVAL;
		return -1;
	}
	name=gui_desktop_entry_resolve_name(entry,locale);
	if(!name&&entry->name[0])name=entry->name;
	if(!name||strlen(name)>=GUI_DESKTOP_ENTRY_NAME_MAX){
		free(text),free(entry),errno=EINVAL;
		return -1;
	}
	strcpy(text,name);
	title->entry=entry,title->text=text;
	return 0;
}

void user_app_title_free(user_app_title*title){
	if(!title)return;
	free(title->entry);
	free(title->text);
	*title=(user_app_title){0};
}
