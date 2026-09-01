/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"mobile-history.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>

#define DESKTOP_SHELL_MOBILE_HISTORY_INITIAL_CAPACITY 8U

static int desktop_shell_mobile_history_reserve(
	desktop_shell_mobile_history*history,size_t required
){
	uint32_t*items;
	size_t capacity;
	if(required<=history->capacity)return 0;
	capacity=history->capacity?:DESKTOP_SHELL_MOBILE_HISTORY_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*items)){errno=EOVERFLOW;return -1;}
	if(!(items=realloc(history->items,capacity*sizeof(*items))))return -1;
	history->items=items,history->capacity=capacity;
	return 0;
}

int desktop_shell_mobile_history_push(
	desktop_shell_mobile_history*history,uint32_t view
){
	if(!history){errno=EINVAL;return -1;}
	if(history->count==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(desktop_shell_mobile_history_reserve(history,history->count+1U)<0)return -1;
	history->items[history->count++]=view;
	return 0;
}

int desktop_shell_mobile_history_pop(
	desktop_shell_mobile_history*history,uint32_t*view
){
	if(!history||!view){errno=EINVAL;return -1;}
	if(!history->count)return 0;
	*view=history->items[--history->count];
	return 1;
}

void desktop_shell_mobile_history_clear(
	desktop_shell_mobile_history*history
){
	if(history)history->count=0;
}

void desktop_shell_mobile_history_destroy(
	desktop_shell_mobile_history*history
){
	if(!history)return;
	free(history->items);
	*history=(desktop_shell_mobile_history){0};
}
