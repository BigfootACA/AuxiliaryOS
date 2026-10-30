/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include"../nettools.h"
#include"netd.h"

int netd_profile_create_objects(netd*n,netd_profile*profile){
	char path[NETD_PATH_MAX];
	int r;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Profiles/%s",profile->id);
	profile->summary_prop=ipcbus_create_property(n->bus,path,"Summary",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(profile->summary_prop<0)return errno;
	if((r=ipcbus_chmod(profile->summary_prop,0444)))return errno;
	profile->events=ipcbus_create_channel(n->bus,path,"Events");
	if(profile->events<0)return errno;
	if((r=ipcbus_chmod(profile->events,0444)))return errno;
	return 0;
}
