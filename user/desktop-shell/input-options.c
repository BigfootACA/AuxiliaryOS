/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-options.h"
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<sys/window.h>

#define DESKTOP_SHELL_INPUT_INITIAL_CAPACITY 8U

static int desktop_shell_input_specs_reserve(
	desktop_shell_input_specs*specs,size_t needed
){
	desktop_shell_input_spec*items;
	size_t capacity;
	if(needed<=specs->capacity)return 0;
	capacity=specs->capacity?:DESKTOP_SHELL_INPUT_INITIAL_CAPACITY;
	while(capacity<needed){
		if(capacity>SIZE_MAX/2U){
			capacity=needed;
			break;
		}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*items)){errno=EOVERFLOW;return -1;}
	items=realloc(specs->items,capacity*sizeof(*items));
	if(!items)return -1;
	specs->items=items;
	specs->capacity=capacity;
	return 0;
}

int desktop_shell_input_specs_add(
	desktop_shell_input_specs*specs,const char*path,
	unsigned output,bool output_bound
){
	if(!specs||!path||!path[0]||(output_bound&&output>WINDOW_OUTPUT_INDEX_MAX)){
		errno=EINVAL;
		return -1;
	}
	if(specs->count==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(desktop_shell_input_specs_reserve(specs,specs->count+1U)<0)return -1;
	specs->items[specs->count++]=(desktop_shell_input_spec){
		.path=path,
		.output=output_bound?output:0,
		.output_bound=output_bound,
	};
	return 0;
}

void desktop_shell_input_specs_clear(desktop_shell_input_specs*specs){
	if(!specs)return;
	free(specs->items);
	specs->items=NULL;
	specs->count=0;
	specs->capacity=0;
}
