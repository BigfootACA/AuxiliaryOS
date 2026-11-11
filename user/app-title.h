/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_APP_TITLE_H
#define AUXILIARYOS_USER_APP_TITLE_H

#include<gui/desktop-entry.h>

typedef struct user_app_title{
	gui_desktop_entry*entry;
	char*text;
}user_app_title;

extern int user_app_title_load(
	user_app_title*title,const char*path,const char*locale
);
extern void user_app_title_free(user_app_title*title);

#endif
