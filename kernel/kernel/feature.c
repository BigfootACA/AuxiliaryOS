/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * CPU Features
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<libfdt.h>
#include<stdint.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/memory.h>
#include<kernel/core/feature.h>

struct cpu_feature{
	const cpu_feature_info*info;
	cpu_feature_status status;
};

static list_ext**get_features_list(void){
	static list_ext*cpu_features=NULL;
	return &cpu_features;
}

static bool feat_id_cmp(list*l,void*d){
	LIST_DATA_DECLARE(f0,l,cpu_feature*);
	if(unlikely(!f0||!f0->info||!f0->info->id))return false;
	return d&&strcmp(f0->info->id,(char*)d)==0;
}

bool cpu_feature_is_available_by_id(const char*id){
	return cpu_feature_get_status_by_id(id)==CPU_FEAT_ENABLED;
}

cpu_feature_status cpu_feature_get_status_by_id(const char*id){
	if(unlikely(!id||!*id))return CPU_FEAT_NOT_SUPPORTED;
	return cpu_feature_get_status(cpu_feature_lookup_by_id(id));
}

void cpu_feature_set_supported_by_id(const char*id){
	cpu_feature_set_supported(cpu_feature_lookup_by_id(id));
}

void cpu_feature_set_unsupported_by_id(const char*id){
	cpu_feature_set_unsupported(cpu_feature_lookup_by_id(id));
}

cpu_feature*cpu_feature_lookup_by_id(const char*id){
	list_ext*l,**lst;
	if(unlikely(!id||!*id))return NULL;
	if(unlikely(!(lst=get_features_list())))return NULL;
	l=(list_ext*)list_search_one((list*)*lst,feat_id_cmp,(char*)id);
	return l?LIST_DATA(l,cpu_feature*):NULL;
}

bool cpu_feature_is_available(cpu_feature*feat){
	return cpu_feature_get_status(feat)==CPU_FEAT_ENABLED;
}

const char*cpu_feature_get_id(cpu_feature*feat){
	if(unlikely(!feat||!feat->info))return NULL;
	return feat->info->id;
}

const char*cpu_feature_get_name(cpu_feature*feat){
	if(unlikely(!feat||!feat->info))return NULL;
	return feat->info->name;
}

const char*cpu_feature_get_description(cpu_feature*feat){
	if(unlikely(!feat||!feat->info))return NULL;
	return feat->info->desc;
}

cpu_feature_status cpu_feature_get_status(cpu_feature*feat){
	if(unlikely(!feat||!feat->info))return CPU_FEAT_NOT_SUPPORTED;
	return feat->status;
}

bool cpu_feature_set_status(cpu_feature*feat,cpu_feature_status status){
	if(unlikely(!feat||!feat->info))return false;
	feat->status=status;
	return true;
}

void cpu_feature_set_supported(cpu_feature*feat){
	if(unlikely(!feat||!feat->info))return;
	if(cpu_feature_get_status(feat)==CPU_FEAT_NOT_SUPPORTED){
		cpu_feature_set_status(feat,CPU_FEAT_ENABLED);
		if(feat->info->enable_func){
			cpu_feature_status st=feat->status;
			int r=feat->info->enable_func(feat);
			if(r==0)st=CPU_FEAT_NOT_SUPPORTED;
			if(r==1)st=CPU_FEAT_ENABLED;
			if(r<0)st=CPU_FEAT_BROKEN;
			cpu_feature_set_status(feat,st);
		}
	}
}

void cpu_feature_set_unsupported(cpu_feature*feat){
	if(unlikely(!feat||!feat->info))return;
	cpu_feature_set_status(feat,CPU_FEAT_NOT_SUPPORTED);
}

const cpu_feature_info*cpu_feature_get_info(cpu_feature*feat){
	if(unlikely(!feat||!feat->info))return NULL;
	return feat->info;
}

cpu_feature_status cpu_feature_recheck(cpu_feature*feat){
	int r;
	if(unlikely(!feat||!feat->info))return CPU_FEAT_NOT_SUPPORTED;
	if(feat->info->check_func){
		cpu_feature_status st=feat->status;
		r=feat->info->check_func(feat);
		if(r==0)st=CPU_FEAT_NOT_SUPPORTED;
		if(r==1)st=CPU_FEAT_ENABLED;
		if(r<0)st=CPU_FEAT_BROKEN;
		cpu_feature_set_status(feat,st);
	}
	if(feat->info->enable_func&&feat->status==CPU_FEAT_ENABLED){
		cpu_feature_status st=feat->status;
		r=feat->info->enable_func(feat);
		if(r==0)st=CPU_FEAT_NOT_SUPPORTED;
		if(r==1)st=CPU_FEAT_ENABLED;
		if(r<0)st=CPU_FEAT_BROKEN;
		cpu_feature_set_status(feat,st);
	}
	return feat->status;
}

cpu_feature*cpu_feature_add(const cpu_feature_info*info){
	list_ext**lst;
	cpu_feature*feat;
	if(unlikely(!info||!info->id||!info->name))EPRET(EINVAL);
	if(!(lst=get_features_list()))EPRET(ENOTSUP);
	if(cpu_feature_lookup_by_id(info->id))EPRET(EEXIST);
	if(!(feat=zalloc(sizeof(cpu_feature))))EPRET(ENOMEM);
	feat->info=info,feat->status=info->default_status;
	if(feat->status==CPU_FEAT_NOT_SUPPORTED)
		cpu_feature_recheck(feat);
	list_obj_add_new(lst,feat);
	return feat;
}

void cpu_feature_recheck_all(void){
	list_ext**lst,*l;
	if(unlikely(!(lst=get_features_list())))return;
	if(likely((l=list_first_ext(*lst))))do{
		LIST_DATA_DECLARE(feat,l,cpu_feature*);
		cpu_feature_recheck(feat);
	}while((l=list_next_ext(l)));
}

void cpu_feature_init(void){
	list_ext**lst,*l;
	char features[2048];
	memzero(features,sizeof(features));
	if(unlikely(!(lst=get_features_list())))return;
	FOREACH_INITDATA(INITDATA_CPU_FEATURE,i)
		cpu_feature_add(i.data->value);
	FOREACH_INITDATA(INITDATA_CPU_FEATURE_CHECK,i)
		((runnable_t*)i.data->value)(NULL);
	if(likely((l=list_first_ext(*lst))))do{
		LIST_DATA_DECLARE(feat,l,cpu_feature*);
		if(!cpu_feature_is_available(feat))continue;
		const char*id=cpu_feature_get_id(feat);
		const char*name=cpu_feature_get_name(feat);
		log_verbose("Found CPU Feature %s (%s)",id,name);
		if(features[0])strlcat(features,", ",sizeof(features));
		strlcat(features,id,sizeof(features));
	}while((l=list_next_ext(l)));
	if(features[0])log_debug("Found CPU Features: %s",features);
}
