/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-dt.h"
#include<stdlib.h>

#define NAMESPACE_GROW 16

void acpi_namespace_init(acpi_namespace*namespace){
	memset(namespace,0,sizeof(*namespace));
}

void acpi_namespace_free(acpi_namespace*namespace){
	free(namespace->entries);
	acpi_namespace_init(namespace);
}

static void append(char*path,size_t size,const char*text){
	size_t used=strlen(path),length=strlen(text);
	if(used+length>=size)length=size-used-1;
	memcpy(path+used,text,length);
	path[used+length]=0;
}

/*
 * IORT names devices by path and the OS compares it as a string with what
 * the interpreter reports, which pads every segment: "\_SB_.UFS0".
 */
static void append_padded(char*path,size_t size,const char*source){
	char segment[5];
	while(*source=='\\'||*source=='^'){
		segment[0]=*source++;
		segment[1]=0;
		append(path,size,segment);
	}
	for(;;){
		size_t used;
		for(used=0;used<4&&source[used]&&source[used]!='.';used++)segment[used]=source[used];
		if(!used)return;
		while(used<4)segment[used++]='_';
		segment[4]=0;
		append(path,size,segment);
		while(*source&&*source!='.')source++;
		if(*source!='.')return;
		source++;
		append(path,size,".");
	}
}

static int add(acpi_namespace*namespace,int node,const char*scope,const char*name,bool pad){
	if(strlen(scope)+1+strlen(name)+1>ACPI_NAMESPACE_PATH_MAX){
		acpi_dt_error("%s.%s is too long a path",scope,name);
		return ENAMETOOLONG;
	}
	if(namespace->count==namespace->capacity){
		size_t capacity=namespace->capacity+NAMESPACE_GROW;
		acpi_namespace_entry*entries=realloc(namespace->entries,capacity*sizeof(*entries));
		if(!entries)return ENOMEM;
		namespace->entries=entries;
		namespace->capacity=capacity;
	}
	acpi_namespace_entry*entry=namespace->entries+namespace->count++;
	entry->node=node;
	entry->path[0]=0;
	if(pad){
		append_padded(entry->path,sizeof(entry->path),scope);
		append(entry->path,sizeof(entry->path),".");
		append_padded(entry->path,sizeof(entry->path),name);
	}else{
		append(entry->path,sizeof(entry->path),scope);
		append(entry->path,sizeof(entry->path),".");
		append(entry->path,sizeof(entry->path),name);
	}
	return 0;
}

int acpi_namespace_record(acpi_namespace*namespace,int node,const char*scope,const char*name){
	return add(namespace,node,scope,name,true);
}

int acpi_namespace_record_verbatim(acpi_namespace*namespace,int node,const char*scope,const char*name){
	return add(namespace,node,scope,name,false);
}

const char*acpi_namespace_lookup(const acpi_namespace*namespace,int node){
	for(size_t i=0;i<namespace->count;i++)if(namespace->entries[i].node==node)return namespace->entries[i].path;
	return NULL;
}
