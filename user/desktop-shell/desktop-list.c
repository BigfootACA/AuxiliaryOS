/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"desktop-list.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>

#define DESKTOP_SHELL_DESKTOP_INITIAL_CAPACITY 8U

size_t desktop_shell_desktop_list_find(const desktop_shell_desktop_list*list,uint32_t id){
	if(!list)return SIZE_MAX;
	for(size_t index=0;index<list->count;index++)if(list->items[index]==id)return index;
	return SIZE_MAX;
}

int desktop_shell_desktop_list_append(desktop_shell_desktop_list*list,uint32_t id){
	size_t capacity;
	uint32_t*items;
	if(!list){errno=EINVAL;return -1;}
	if(list->count==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(list->count<list->capacity){list->items[list->count++]=id;return 0;}
	capacity=list->capacity?:DESKTOP_SHELL_DESKTOP_INITIAL_CAPACITY;
	while(capacity<=list->count){
		if(capacity>SIZE_MAX/2U){capacity=list->count+1U;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*items)){errno=EOVERFLOW;return -1;}
	items=realloc(list->items,capacity*sizeof(*items));
	if(!items)return -1;
	list->items=items;
	list->capacity=capacity;
	list->items[list->count++]=id;
	return 0;
}

static void desktop_shell_desktop_swap(uint32_t*left,uint32_t*right){
	uint32_t value=*left;
	*left=*right;
	*right=value;
}

static void desktop_shell_desktop_sift(uint32_t*items,size_t root,size_t count){
	if(count<2U)return;
	while(root<=(count-2U)/2U){
		size_t child=root*2U+1U;
		if(child+1U<count&&items[child]<items[child+1U])child++;
		if(items[root]>=items[child])return;
		desktop_shell_desktop_swap(&items[root],&items[child]);
		root=child;
	}
}

void desktop_shell_desktop_list_sort(desktop_shell_desktop_list*list){
	size_t unique=0;
	if(!list||list->count<2U)return;
	for(size_t root=list->count/2U;root;root--)
		desktop_shell_desktop_sift(list->items,root-1U,list->count);
	for(size_t count=list->count;count>1U;count--){
		desktop_shell_desktop_swap(&list->items[0],&list->items[count-1U]);
		desktop_shell_desktop_sift(list->items,0,count-1U);
	}
	for(size_t index=0;index<list->count;index++)
		if(!unique||list->items[index]!=list->items[unique-1U])
			list->items[unique++]=list->items[index];
	list->count=unique;
}

void desktop_shell_desktop_list_clear(desktop_shell_desktop_list*list){
	if(!list)return;
	free(list->items);
	*list=(desktop_shell_desktop_list){0};
}
