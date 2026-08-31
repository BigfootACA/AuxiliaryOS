/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"output-list.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>

#define DESKTOP_SHELL_OUTPUT_INITIAL_CAPACITY 8U

static int desktop_shell_output_list_reserve(
	desktop_shell_output_list*list,size_t required
){
	unsigned*items;
	size_t capacity;
	if(required<=list->capacity)return 0;
	capacity=list->capacity?:DESKTOP_SHELL_OUTPUT_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*items)){errno=EOVERFLOW;return -1;}
	if(!(items=realloc(list->items,capacity*sizeof(*items))))return -1;
	list->items=items,list->capacity=capacity;
	return 0;
}

bool desktop_shell_output_list_contains(
	const desktop_shell_output_list*list,unsigned output
){
	if(!list)return false;
	for(size_t index=0;index<list->count;index++)
		if(list->items[index]==output)return true;
	return false;
}

bool desktop_shell_output_parse_name(const char*name,unsigned*output){
	char*end;
	const char*digit;
	unsigned long value;
	if(!name||!output||strncmp(name,"window",6)||!name[6])return false;
	for(digit=name+6;*digit;digit++)if(*digit<'0'||*digit>'9')return false;
	errno=0;
	value=strtoul(name+6,&end,10);
	if(errno||end==name+6||*end||value>WINDOW_OUTPUT_INDEX_MAX)return false;
	*output=(unsigned)value;
	return true;
}

int desktop_shell_output_list_add(
	desktop_shell_output_list*list,unsigned output
){
	if(!list||output>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	if(desktop_shell_output_list_contains(list,output)){errno=EEXIST;return -1;}
	if(list->count==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(desktop_shell_output_list_reserve(list,list->count+1U)<0)return -1;
	list->items[list->count++]=output;
	return 0;
}

void desktop_shell_output_list_sort(desktop_shell_output_list*list){
	if(!list)return;
	for(size_t index=1;index<list->count;index++){
		unsigned output=list->items[index];
		size_t position=index;
		while(position&&output<list->items[position-1U]){
			list->items[position]=list->items[position-1U];
			position--;
		}
		list->items[position]=output;
	}
}

void desktop_shell_output_list_destroy(desktop_shell_output_list*list){
	if(!list)return;
	free(list->items);
	*list=(desktop_shell_output_list){0};
}
