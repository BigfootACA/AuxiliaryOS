/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-private.h"
#include<errno.h>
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
		bootmenu_wire_bool(writer,"bad",entry->bad);
		ipcbus_write_key(writer,"action");
		ipcbus_write_int(writer,entry->action);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
	ipcbus_write_key(writer,"order");
	ipcbus_write_string(writer,"");
	ipcbus_write_key(writer,"hidden");
	ipcbus_write_string(writer,"");
	ipcbus_write_key(writer,"next_id");
	ipcbus_write_string(writer,"");
	ipcbus_write_map_end(writer);
}

/* A string field cut to fit, or empty when it is missing or not a string. */
static void bootmenu_wire_copy(ipcbus_view entry,const char*key,char*out,size_t size){
	size_t length=0;
	const char*text=ipcbus_view_string(ipcbus_view_get(entry,key),&length);
	if(!text)length=0;
	if(length>=size)length=size-1U;
	if(length)memcpy(out,text,length);
	out[length]=0;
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
	/* A producer may advertise the policy alongside entries; callers can apply it. */
	count=ipcbus_view_count(entries);
	for(size_t index=0;index<count;index++){
		ipcbus_view item=ipcbus_view_at(entries,index);
		bootmenu_entry*entry;
		bool flag=false;
		int64_t action;
		if(ipcbus_view_type(item)!=IPCBUS_TYPE_MAP)continue;
		if(!ipcbus_view_int(ipcbus_view_get(item,"action"),&action)||
		   action<BOOTMENU_ACTION_CONTINUE||action>BOOTMENU_ACTION_FOLDER)continue;
		if(!(entry=bootmenu_list_add(list)))return -1;
		bootmenu_wire_copy(item,"id",entry->id,sizeof(entry->id));
		bootmenu_wire_copy(item,"parent",entry->parent,sizeof(entry->parent));
		bootmenu_wire_copy(item,"title",entry->title,sizeof(entry->title));
		bootmenu_wire_copy(item,"detail",entry->detail,sizeof(entry->detail));
		bootmenu_wire_copy(item,"backend",entry->backend,sizeof(entry->backend));
		bootmenu_wire_copy(item,"badge",entry->badge,sizeof(entry->badge));
		bootmenu_wire_copy(item,"icon",entry->icon,sizeof(entry->icon));
		bootmenu_wire_copy(item,"version",entry->version,sizeof(entry->version));
		entry->bad=ipcbus_view_bool(ipcbus_view_get(item,"bad"),&flag)&&flag;
		entry->action=(bootmenu_action)action;
		if(!entry->id[0])list->count--;
	}
	return 0;
}
