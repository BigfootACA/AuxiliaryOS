/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

/*
 * What bootmgrd publishes as its Entries property and the Boot Menu reads
 * back: the scan's generation and the entries, each with what a menu shows
 * of it and the id Boot takes. The image's path and arguments stay with
 * bootmgrd, which is the one to start it.
 */
static void bootmenu_wire_string(ipcbus_writer*writer,const char*key,const char*value){
	ipcbus_write_key(writer,key);
	ipcbus_write_string(writer,value);
}

static void bootmenu_wire_bool(ipcbus_writer*writer,const char*key,bool value){
	ipcbus_write_key(writer,key);
	ipcbus_write_bool(writer,value);
}

void bootmenu_wire_write(ipcbus_writer*writer,uint64_t generation,const bootmenu_list*list){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"generation");
	ipcbus_write_int(writer,(int64_t)generation);
	ipcbus_write_key(writer,"entries");
	ipcbus_write_array_begin(writer);
	for(size_t index=0;list&&index<list->count;index++){
		const bootmenu_entry*entry=&list->entries[index];
		ipcbus_write_map_begin(writer);
		bootmenu_wire_string(writer,"id",entry->id);
		bootmenu_wire_string(writer,"parent",entry->parent);
		bootmenu_wire_string(writer,"title",entry->title);
		bootmenu_wire_string(writer,"detail",entry->detail);
		bootmenu_wire_string(writer,"backend",entry->backend);
		bootmenu_wire_string(writer,"badge",entry->badge);
		bootmenu_wire_string(writer,"icon",entry->icon);
		bootmenu_wire_string(writer,"version",entry->version);
		bootmenu_wire_bool(writer,"boot_number_valid",entry->boot_number_valid);
		ipcbus_write_key(writer,"boot_number");
		ipcbus_write_int(writer,(int64_t)entry->boot_number);
		bootmenu_wire_bool(writer,"bad",entry->bad);
		ipcbus_write_key(writer,"action");
		ipcbus_write_int(writer,entry->action);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
	ipcbus_write_key(writer,"order");
	ipcbus_write_string(writer,list?list->order:"");
	ipcbus_write_key(writer,"hidden");
	ipcbus_write_string(writer,list?list->hidden:"");
	ipcbus_write_key(writer,"next_id");
	ipcbus_write_string(writer,list?list->next_id:"");
	ipcbus_write_map_end(writer);
}

/* A string field cut to fit, or empty when it is missing or not a string. */
static int bootmenu_wire_copy(ipcbus_view entry,const char*key,char*out,size_t size){
	size_t length=0;
	const char*text=ipcbus_view_string(ipcbus_view_get(entry,key),&length);
	if(!text||length>=size){errno=E2BIG;return -1;}
	if(length)memcpy(out,text,length);
	out[length]=0;
	return 0;
}

int bootmenu_wire_read(ipcbus_view value,uint64_t*generation,bootmenu_list*list){
	ipcbus_view entries=ipcbus_view_get(value,"entries");
	int64_t number=0;
	size_t count;
	if(!list||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY||
		!ipcbus_view_int(ipcbus_view_get(value,"generation"),&number)||number<0){
		errno=EPROTO;
		return -1;
	}
	if(generation)*generation=(uint64_t)number;
	count=ipcbus_view_count(entries);
	if(count>BOOTMENU_ENTRY_MAX)count=BOOTMENU_ENTRY_MAX;
	for(size_t index=0;index<count;index++){
		ipcbus_view item=ipcbus_view_at(entries,index);
		bootmenu_entry*parsed;
		bool flag=false;
		int64_t action;
		if(ipcbus_view_type(item)!=IPCBUS_TYPE_MAP)continue;
		if(!ipcbus_view_int(ipcbus_view_get(item,"action"),&action)||
		   action<BOOTMENU_ACTION_CONTINUE||action>BOOTMENU_ACTION_FOLDER)continue;
		if(!(parsed=calloc(1,sizeof(*parsed))))return -1;
		if(bootmenu_wire_copy(item,"id",parsed->id,sizeof(parsed->id))<0||
		   bootmenu_wire_copy(item,"parent",parsed->parent,sizeof(parsed->parent))<0||
		   bootmenu_wire_copy(item,"title",parsed->title,sizeof(parsed->title))<0||
		   bootmenu_wire_copy(item,"detail",parsed->detail,sizeof(parsed->detail))<0||
		   bootmenu_wire_copy(item,"backend",parsed->backend,sizeof(parsed->backend))<0||
		   bootmenu_wire_copy(item,"badge",parsed->badge,sizeof(parsed->badge))<0||
		   bootmenu_wire_copy(item,"icon",parsed->icon,sizeof(parsed->icon))<0||
		   bootmenu_wire_copy(item,"version",parsed->version,sizeof(parsed->version))<0){
			free(parsed);
			continue;
		}
		if(!parsed->id[0]){free(parsed);continue;}
		if(ipcbus_view_bool(ipcbus_view_get(item,"boot_number_valid"),&flag)&&flag){
			if(!ipcbus_view_int(ipcbus_view_get(item,"boot_number"),&number)||
			   number<0||number>UINT16_MAX){free(parsed);continue;}
			parsed->boot_number=(uint16_t)number;
			parsed->boot_number_valid=true;
		}
		flag=false;
		parsed->bad=ipcbus_view_bool(ipcbus_view_get(item,"bad"),&flag)&&flag;
		parsed->action=(bootmenu_action)action;
		for(size_t at=0;at<list->count;at++)
			if(!strcmp(list->entries[at].id,parsed->id)){parsed->id[0]=0;break;}
		if(!parsed->id[0]){free(parsed);continue;}
		if(list->count>=BOOTMENU_ENTRY_MAX){free(parsed);break;}
		{
			bootmenu_entry*entry=bootmenu_list_add(list);
			if(!entry){free(parsed);return -1;}
			*entry=*parsed;
		}
		free(parsed);
	}
	if(bootmenu_wire_copy(value,"order",list->order,sizeof(list->order))<0||
	   bootmenu_wire_copy(value,"hidden",list->hidden,sizeof(list->hidden))<0||
	   bootmenu_wire_copy(value,"next_id",list->next_id,sizeof(list->next_id))<0)return -1;
	return 0;
}
