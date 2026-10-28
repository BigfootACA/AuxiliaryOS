/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-private.h"
#include<aux-log.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>

/* Menu order: a backend's entries follow those of the backends before it. */
static const bootmenu_backend*const bootmenu_backends[]={
	&bootmenu_backend_bls,
	&bootmenu_backend_uefi,
};

static bool bootmenu_volume_used(const bootmenu_volume*volume,const bootmenu_list*list){
	size_t length=strlen(volume->root);
	for(size_t index=0;index<list->count;index++)
		if(!strncmp(list->entries[index].path,volume->root,length)&&
			list->entries[index].path[length]=='/')return true;
	return false;
}

int bootmenu_scan(bootmenu_list*list){
	bootmenu_volume*volumes;
	size_t count;
	if(!list){errno=EINVAL;return -1;}
	if(bootmenu_scan_volumes(&volumes,&count)<0)return -1;
	for(size_t index=0;index<sizeof(bootmenu_backends)/sizeof(bootmenu_backends[0]);index++){
		const bootmenu_backend*backend=bootmenu_backends[index];
		size_t before=list->count;
		if(backend->scan(volumes,count,list)<0){
			fprintf(stderr,"bootmenu: %s scan failed: %s\n",backend->name,strerror(errno));
			list->count=before;
		}
	}
	/*
	 * Looking at a volume through its URL mounts it until it is unmounted;
	 * one with nothing to boot is let go again.
	 */
	for(size_t index=0;index<count;index++){
		char root[sizeof(volumes[index].root)+1U];
		if(bootmenu_volume_used(&volumes[index],list))continue;
		snprintf(root,sizeof(root),"%s/",volumes[index].root);
		(void)umount(root);
	}
	aux_log(AUX_LOG_INFO,"bootmenu","%zu volumes, %zu entries",count,list->count);
	free(volumes);
	return 0;
}
