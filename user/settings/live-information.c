/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"live-information.h"
#include<gui/i18n.h>
#include<errno.h>
#include<net/if.h>
#include<stdio.h>
#include<string.h>

enum settings_live_information_page{
	SETTINGS_LIVE_INFORMATION_NONE,
	SETTINGS_LIVE_INFORMATION_INPUT,
	SETTINGS_LIVE_INFORMATION_NETWORK,
	SETTINGS_LIVE_INFORMATION_SYSTEM,
};

static void settings_live_information_reset(settings_live_information*information){
	information->reset(information->reset_user);
}

static void settings_live_information_add(
	settings_live_information*information,const char*label,
	settings_menu_action action,void*user
){
	if(!label)return;
	(void)settings_row_menu_add(information->menu,label,action,user);
}

int settings_live_information_init(
	settings_live_information*information,settings_menu*menu,
	const settings_backend_ops*backend,void(*reset)(void*user),void*reset_user,
	settings_menu_action back,void*back_user
){
	if(!information||!menu||!backend||!reset||!back){errno=EINVAL;return -1;}
	memset(information,0,sizeof(*information));
	if(settings_model_init(
		&information->model,backend,NULL,SETTINGS_THEME_DARK,GUI_THEME_DESKTOP
	)<0)return -1;
	information->menu=menu,information->reset=reset,information->reset_user=reset_user;
	information->back=back,information->back_user=back_user;
	return 0;
}

void settings_live_information_destroy(settings_live_information*information){
	if(!information)return;
	settings_model_destroy(&information->model);
	memset(information,0,sizeof(*information));
}

void settings_live_information_show_input(void*opaque){
	settings_live_information*information=opaque;
	char line[160];
	if(!information)return;
	settings_live_information_reset(information);
	information->page=SETTINGS_LIVE_INFORMATION_INPUT;
	settings_live_information_add(
		information,_("Back"),information->back,information->back_user
	);
	settings_live_information_add(
		information,_("Refresh"),settings_live_information_show_input,information
	);
	settings_live_information_add(information,_("Input devices"),NULL,NULL);
	if(!information->model.input_source_count){
		settings_live_information_add(
			information,_("No input source observed"),NULL,NULL
		);
		return;
	}
	for(size_t index=0;index<information->model.input_source_count;index++){
		const settings_input_source*source=&information->model.input_sources[index];
		snprintf(
			line,sizeof(line),"%s %04x:%04x bus %04x, %llu events",
			settings_input_kind_name(source->kind),source->vendor,source->product,
			source->bustype,(unsigned long long)source->events
		);
		settings_live_information_add(information,line,NULL,NULL);
		snprintf(
			line,sizeof(line),"  version %04x, sequence %llu, last %llu ms",
			source->version,(unsigned long long)source->sequence,
			(unsigned long long)source->timestamp_ms
		);
		settings_live_information_add(information,line,NULL,NULL);
	}
}

void settings_live_information_show_network(void*opaque){
	settings_live_information*information=opaque;
	char line[192];
	int saved=0;
	if(!information)return;
	if(settings_model_refresh(&information->model,SETTINGS_PAGE_NETWORK)<0)saved=errno;
	settings_live_information_reset(information);
	information->page=SETTINGS_LIVE_INFORMATION_NETWORK;
	settings_live_information_add(
		information,_("Back"),information->back,information->back_user
	);
	settings_live_information_add(
		information,_("Refresh"),settings_live_information_show_network,information
	);
	if(saved){
		snprintf(line,sizeof(line),"Network refresh failed: %s",strerror(saved));
		settings_live_information_add(information,line,NULL,NULL);
	}
	if(!information->model.network.count){
		settings_live_information_add(
			information,_("No network interfaces"),NULL,NULL
		);
		return;
	}
	for(size_t index=0;index<information->model.network.count;index++){
		const settings_network_interface*item=&information->model.network.interfaces[index];
		char mac[24]="--";
		if(item->mac_valid)snprintf(
			mac,sizeof(mac),"%02x:%02x:%02x:%02x:%02x:%02x",
			item->mac[0],item->mac[1],item->mac[2],item->mac[3],item->mac[4],item->mac[5]
		);
		snprintf(
			line,sizeof(line),"%s: %s%s, MTU %d",item->name,
			item->flags&IFF_UP?"UP":"DOWN",item->flags&IFF_RUNNING?", RUNNING":"",item->mtu
		);
		settings_live_information_add(information,line,NULL,NULL);
		snprintf(
			line, sizeof(line), "  IPv4 %s%s%s",
			item->address_valid ? item->ipv4 : "--",
			item->address_valid && item->netmask[0] ? " / " : "",
			item->address_valid && item->netmask[0] ? item->netmask : ""
		);
		settings_live_information_add(information, line, NULL, NULL);
		snprintf(line, sizeof(line), "  MAC %s", mac);
		settings_live_information_add(information, line, NULL, NULL);
	}
}

void settings_live_information_show_system(void*opaque){
	settings_live_information*information=opaque;
	const settings_system_info*info;
	char line[192];
	int saved=0;
	if(!information)return;
	if(settings_model_refresh(&information->model,SETTINGS_PAGE_SYSTEM)<0)saved=errno;
	settings_live_information_reset(information);
	information->page=SETTINGS_LIVE_INFORMATION_SYSTEM;
	settings_live_information_add(
		information,_("Back"),information->back,information->back_user
	);
	settings_live_information_add(
		information,_("Refresh"),settings_live_information_show_system,information
	);
	if(saved){
		snprintf(line,sizeof(line),"System refresh failed: %s",strerror(saved));
		settings_live_information_add(information,line,NULL,NULL);
		return;
	}
	info=&information->model.system;
	snprintf(line,sizeof(line),"System: %s %s",info->sysname,info->release);
	settings_live_information_add(information,line,NULL,NULL);
	snprintf(line,sizeof(line),"Version: %s",info->version);
	settings_live_information_add(information,line,NULL,NULL);
	snprintf(line,sizeof(line),"Node: %s",info->nodename);
	settings_live_information_add(information,line,NULL,NULL);
	snprintf(line,sizeof(line),"Machine: %s",info->machine);
	settings_live_information_add(information,line,NULL,NULL);
	snprintf(line,sizeof(line),"Processor: %s",info->cpu_name[0]?info->cpu_name:"--");
	settings_live_information_add(information,line,NULL,NULL);
	snprintf(line,sizeof(line),"Logical CPUs: %u",info->cpu_count);
	settings_live_information_add(information,line,NULL,NULL);
	snprintf(
		line,sizeof(line),"Memory: %llu MiB total, %llu MiB free, %llu MiB available",
		(unsigned long long)(info->memory_total_kib/1024U),
		(unsigned long long)(info->memory_free_kib/1024U),
		(unsigned long long)(info->memory_available_kib/1024U)
	);
	settings_live_information_add(information,line,NULL,NULL);
}

int settings_live_information_observe(
	settings_live_information*information,const struct window_event*event
){
	size_t count;
	if(!information||!event){errno=EINVAL;return -1;}
	count=information->model.input_source_count;
	if(settings_model_observe_input(&information->model,event)<0)return -1;
	if(information->page==SETTINGS_LIVE_INFORMATION_INPUT&&
		information->model.input_source_count!=count){
		settings_live_information_show_input(information);
		return 1;
	}
	return 0;
}
