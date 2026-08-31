/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"launcher-apps.h"
#include<stdbool.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define DESKTOP_SHELL_LAUNCHER_INITIAL_APPS 16U

static int desktop_shell_launcher_apps_reserve(
	desktop_shell_launcher_apps*apps,size_t required
){
	desktop_shell_launcher_app*items;
	size_t*filtered;
	size_t capacity;
	if(required<=apps->capacity)return 0;
	capacity=apps->capacity?:DESKTOP_SHELL_LAUNCHER_INITIAL_APPS;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*items)||capacity>SIZE_MAX/sizeof(*filtered)){
		errno=EOVERFLOW;
		return -1;
	}
	if(!(items=calloc(capacity,sizeof(*items))))return -1;
	if(!(filtered=calloc(capacity,sizeof(*filtered)))){
		free(items);
		return -1;
	}
	if(apps->count)memcpy(items,apps->items,apps->count*sizeof(*items));
	if(apps->filtered_count)
		memcpy(filtered,apps->filtered,apps->filtered_count*sizeof(*filtered));
	free(apps->items);
	free(apps->filtered);
	apps->items=items,apps->filtered=filtered,apps->capacity=capacity;
	return 0;
}

int desktop_shell_launcher_apps_add(
	desktop_shell_launcher_apps*apps,const char*name,const char*program
){
	char*name_copy,*program_copy;
	if(!apps||!name||!name[0]||!program||!program[0]){errno=EINVAL;return -1;}
	for(size_t index=0;index<apps->count;index++)if(!strcmp(apps->items[index].name,name)){
		if(!(program_copy=strdup(program)))return -1;
		free(apps->items[index].program);
		apps->items[index].program=program_copy;
		return 0;
	}
	if(apps->count==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(desktop_shell_launcher_apps_reserve(apps,apps->count+1U)<0)return -1;
	if(!(name_copy=strdup(name)))return -1;
	if(!(program_copy=strdup(program))){
		free(name_copy);
		return -1;
	}
	apps->items[apps->count++]=(desktop_shell_launcher_app){
		.name=name_copy,
		.program=program_copy,
	};
	return 0;
}

int desktop_shell_launcher_apps_add_spec(
	desktop_shell_launcher_apps*apps,const char*spec
){
	const char*separator;
	char*name;
	size_t length;
	int result;
	if(!apps||!spec||!(separator=strchr(spec,'='))||separator==spec||!separator[1]){
		errno=EINVAL;
		return -1;
	}
	length=(size_t)(separator-spec);
	if(!(name=malloc(length+1U)))return -1;
	memcpy(name,spec,length),name[length]=0;
	result=desktop_shell_launcher_apps_add(apps,name,separator+1);
	free(name);
	return result;
}

static unsigned char desktop_shell_launcher_fold(unsigned char value){
	if(value>='A'&&value<='Z')return (unsigned char)(value-'A'+'a');
	return value;
}

static bool desktop_shell_launcher_matches(const char*name,const char*query){
	if(!query[0])return true;
	for(size_t start=0;name[start];start++){
		size_t offset=0;
		while(query[offset]&&name[start+offset]&&
			desktop_shell_launcher_fold((unsigned char)name[start+offset])==
			desktop_shell_launcher_fold((unsigned char)query[offset]))offset++;
		if(!query[offset])return true;
	}
	return false;
}

void desktop_shell_launcher_apps_filter(
	desktop_shell_launcher_apps*apps,const char*query
){
	if(!apps)return;
	if(!query)query="";
	apps->filtered_count=0;
	for(size_t index=0;index<apps->count;index++)
		if(desktop_shell_launcher_matches(apps->items[index].name,query))
			apps->filtered[apps->filtered_count++]=index;
}

void desktop_shell_launcher_apps_clear(desktop_shell_launcher_apps*apps){
	if(!apps)return;
	for(size_t index=0;index<apps->count;index++){
		free(apps->items[index].name);
		free(apps->items[index].program);
	}
	free(apps->items);
	free(apps->filtered);
	*apps=(desktop_shell_launcher_apps){0};
}
