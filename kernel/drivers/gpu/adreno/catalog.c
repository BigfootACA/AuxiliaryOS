/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"

const adreno_info*adreno_info_lookup(uint32_t chipid){
	FOREACH_INITDATA(INITDATA_ADRENO_GPU,item){
		const adreno_info*info=item.data->value;
		if(info->chipid==chipid)return info;
	}
	return NULL;
}
const adreno_info*adreno_info_match(const char*compatible){
	if(!compatible)return NULL;
	FOREACH_INITDATA(INITDATA_ADRENO_GPU,item){
		const adreno_info*info=item.data->value;
		if(!strcmp(info->compatible,compatible))return info;
	}
	return NULL;
}
