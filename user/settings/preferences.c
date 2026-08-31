/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"preferences.h"
#include<gui/wm-protocol.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

int settings_preferences_wm_socket(
	unsigned output,const char*override_path,char*path,size_t path_size
){
	int written;
	if(!path||!path_size||(override_path&&!override_path[0])){errno=EINVAL;return -1;}
	if(override_path)written=snprintf(path,path_size,"%s",override_path);
	else if(output)written=snprintf(path,path_size,"%s.%u",WM_SOCKET_DEFAULT,output);
	else written=snprintf(path,path_size,"%s",WM_SOCKET_DEFAULT);
	if(written<0||(size_t)written>=path_size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

uint32_t settings_preferences_step_dpi(uint32_t dpi,bool increase){
	if(dpi<SETTINGS_PREFERENCES_DPI_MIN)return SETTINGS_PREFERENCES_DPI_MIN;
	if(dpi>SETTINGS_PREFERENCES_DPI_MAX)return SETTINGS_PREFERENCES_DPI_MAX;
	if(increase){
		if(SETTINGS_PREFERENCES_DPI_MAX-dpi<SETTINGS_PREFERENCES_DPI_STEP)
			return SETTINGS_PREFERENCES_DPI_MAX;
		return dpi+SETTINGS_PREFERENCES_DPI_STEP;
	}
	if(dpi-SETTINGS_PREFERENCES_DPI_MIN<SETTINGS_PREFERENCES_DPI_STEP)
		return SETTINGS_PREFERENCES_DPI_MIN;
	return dpi-SETTINGS_PREFERENCES_DPI_STEP;
}

int settings_preferences_commit(
	shell_prefs*current,const shell_prefs*previous,
	const settings_preferences_ops*ops,void*opaque,
	char*status,size_t status_size
){
	int saved;
	if(!current||!previous||!ops||!ops->save||!ops->notify||
		!status||!status_size){errno=EINVAL;return -1;}
	if(ops->save(opaque,current)<0){
		saved=errno?:EIO;
		*current=*previous;
		snprintf(status,status_size,"Save failed: %s",strerror(saved));
		errno=saved;
		return -1;
	}
	if(ops->notify(opaque)<0){
		saved=errno?:EIO;
		snprintf(
			status,status_size,"Saved; desktop reload failed: %s",
			strerror(saved)
		);
		return 1;
	}
	strlcpy(status,"Saved",status_size);
	return 0;
}
