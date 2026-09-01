/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"settings-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define SETTINGS_STORAGE_INITIAL_CAPACITY 16U

static void settings_storage_capacity(size_t current,size_t required,size_t*result){
	size_t capacity=current?:SETTINGS_STORAGE_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	*result=capacity;
}

int settings_network_info_reserve(settings_network_info*info,size_t required){
	settings_network_interface*interfaces;
	size_t capacity;
	if(!info){errno=EINVAL;return -1;}
	if(required<=info->capacity)return 0;
	settings_storage_capacity(info->capacity,required,&capacity);
	if(capacity>SIZE_MAX/sizeof(*interfaces)){errno=EOVERFLOW;return -1;}
	if(!(interfaces=realloc(info->interfaces,capacity*sizeof(*interfaces))))return -1;
	memset(interfaces+info->capacity,0,(capacity-info->capacity)*sizeof(*interfaces));
	info->interfaces=interfaces,info->capacity=capacity;
	return 0;
}

void settings_network_info_reset(settings_network_info*info){
	if(!info)return;
	if(info->interfaces&&info->count)
		memset(info->interfaces,0,info->count*sizeof(*info->interfaces));
	info->count=0;
}

void settings_network_info_destroy(settings_network_info*info){
	if(!info)return;
	free(info->interfaces);
	memset(info,0,sizeof(*info));
}

int settings_model_reserve_input(settings_model*model,size_t required){
	settings_input_source*sources;
	size_t capacity;
	if(!model){errno=EINVAL;return -1;}
	if(required<=model->input_source_capacity)return 0;
	settings_storage_capacity(model->input_source_capacity,required,&capacity);
	if(capacity>SIZE_MAX/sizeof(*sources)){errno=EOVERFLOW;return -1;}
	if(!(sources=realloc(model->input_sources,capacity*sizeof(*sources))))return -1;
	memset(sources+model->input_source_capacity,0,
		(capacity-model->input_source_capacity)*sizeof(*sources));
	model->input_sources=sources,model->input_source_capacity=capacity;
	return 0;
}

void settings_model_destroy(settings_model*model){
	if(!model)return;
	settings_network_info_destroy(&model->network);
	free(model->input_sources);
	memset(model,0,sizeof(*model));
}
