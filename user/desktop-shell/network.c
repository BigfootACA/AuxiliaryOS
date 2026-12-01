/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "network.h"
#include <errno.h>
#include <ipcbus.h>
#include <string.h>

/* The shell asks from its frame loop, so a stuck service must not stall it. */
#define DESKTOP_SHELL_NETWORK_TIMEOUT_MS 200

static bool desktop_shell_network_authorized(int bus,const char *path){
	ipcbus_result result={0};
	bool authorized=false;
	result.timeout_ms=DESKTOP_SHELL_NETWORK_TIMEOUT_MS;
	if(ipcbus_read_property(bus,path,"State",&result)<0)
		return false;
	if(result.status>=0&&
		!ipcbus_view_bool(ipcbus_view_get(result.value,"authorized"),&authorized))
		authorized=false;
	ipcbus_result_release(bus,&result);
	return authorized;
}

int desktop_shell_network_read(int bus,const char *root,desktop_shell_network *network){
	ipcbus_result result={0};
	if(!network){
		errno=EINVAL;
		return -1;
	}
	memset(network,0,sizeof(*network));
	if(bus<0){
		errno=EBADF;
		return -1;
	}
	result.timeout_ms=DESKTOP_SHELL_NETWORK_TIMEOUT_MS;
	if(ipcbus_list(bus,root?root:DESKTOP_SHELL_WIFI_ROOT,&result)<0)
		return -1;
	if(result.status<0){
		errno=-result.status;
		ipcbus_result_release(bus,&result);
		return -1;
	}
	for(size_t index=0;index<ipcbus_view_count(result.value);index++){
		ipcbus_view item=ipcbus_view_at(result.value,index);
		const char *path=ipcbus_view_string(ipcbus_view_get(item,"path"),NULL);
		const char *name=ipcbus_view_string(ipcbus_view_get(item,"name"),NULL);
		if(!path||!name||strcmp(name,"State"))
			continue;
		network->wifi_present=true;
		if(desktop_shell_network_authorized(bus,path)){
			network->wifi_connected=true;
			break;
		}
	}
	ipcbus_result_release(bus,&result);
	return 0;
}
