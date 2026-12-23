/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"app-principal.h"
#include<gui/app-principal.h>
#include<limits.h>
#include<unistd.h>

int desktop_shell_app_principal(uint64_t granted,uint32_t groups){
	if(close_range(3,UINT_MAX,0)<0)return -1;
	return gui_session_app_principal(granted,groups);
}
