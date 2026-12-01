/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-private.h"
#include<aux-log.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>

/* Menu order: a backend with a lower order runs and lists its entries first. */
#define BOOTMENU_BACKEND_LIMIT 8U
static const bootmenu_backend*backends[BOOTMENU_BACKEND_LIMIT];
static size_t backend_count;

int bootmenu_backend_register(const bootmenu_backend*backend){
	if(!backend||!backend->name||!backend->scan)return -1;
	if(backend_count==BOOTMENU_BACKEND_LIMIT){errno=ENOMEM;return -1;}
	size_t at=backend_count;
	while(at&&backends[at-1]->order>backend->order){
		backends[at]=backends[at-1];
		at--;
	}
	backends[at]=backend;
	backend_count++;
	return 0;
}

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
	for(size_t index=0;index<backend_count;index++){
		const bootmenu_backend*backend=backends[index];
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
	aux_log(AUX_LOG_DEBUG,"bootmenu","%zu volumes, %zu entries",count,list->count);
	free(volumes);
	return 0;
}
