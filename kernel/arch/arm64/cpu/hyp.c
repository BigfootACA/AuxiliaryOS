/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 EL2 monitor calls
 *
 */

#define TAG "hypervisor-call"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<limits.h>
#include<platform.h>
#include<kernel/core/log.h>
#include<kernel/mm/cache.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<reference/current_el.h>
#include<hyp.h>

extern hyp_context hyp_last_context;
extern uint64_t hyp_last_sequence;

bool hyp_is_available(void){
	return hyp_cpu_is_available();
}

static int hyp_invoke(hyp_call_data*data){
	if(unlikely(!data))RET(EINVAL);
	if(unlikely(!hyp_call(data)))RET(errno?:ENOTSUP);
	if(unlikely(data->res.error!=0))RET((int)data->res.error);
	return 0;
}

int hyp_get_info(hyp_info*info){
	int r;
	hyp_call_data data;
	if(unlikely(!info))RET(EINVAL);
	memzero(&data,sizeof(data));
	data.req.id=HYP_CALL_INFO;
	if(unlikely((r=hyp_invoke(&data))!=0))return r;
	info->abi_version=data.res.arg0;
	info->features=data.res.arg1;
	info->hcr=data.res.arg2;
	info->sctlr=data.res.arg3;
	return 0;
}

int hyp_tlbi_all(void){
	hyp_call_data data;
	memzero(&data,sizeof(data));
	data.req.id=HYP_CALL_TLBI_ALL;
	return hyp_invoke(&data);
}

uint64_t hyp_get_last_context(hyp_context*context){
	uint64_t before,after;
	if(unlikely(!context))return 0;
	for(unsigned retry=0;retry<3;retry++){
		cache_inv_data(&hyp_last_sequence,sizeof(hyp_last_sequence));
		before=__atomic_load_n(&hyp_last_sequence,__ATOMIC_ACQUIRE);
		if(!before)return 0;
		if(before&1)continue;
		cache_inv_data(&hyp_last_context,sizeof(hyp_last_context));
		memcpy(context,&hyp_last_context,sizeof(*context));
		cache_inv_data(&hyp_last_sequence,sizeof(hyp_last_sequence));
		after=__atomic_load_n(&hyp_last_sequence,__ATOMIC_ACQUIRE);
		if(before==after&&!(after&1))return after;
	}
	return 0;
}

int hyp_call_jump(
	uint64_t target,bool light,
	uint64_t a0,uint64_t a1,uint64_t a2,
	uint64_t a3,uint64_t a4,uint64_t a5
){
	hyp_call_data data;
	if(unlikely(!target||target>PHY_ADDR_MAX||(target&3)))RET(EINVAL);
	memzero(&data,sizeof(data));
	data.req.id=light?HYP_CALL_JUMP_LIGHT:HYP_CALL_JUMP;
	data.req.arg[0]=target;
	data.req.arg[1]=a0;
	data.req.arg[2]=a1;
	data.req.arg[3]=a2;
	data.req.arg[4]=a3;
	data.req.arg[5]=a4;
	data.req.arg[6]=a5;
	log_notice("jump to 0x%"FMT_H64" via hypervisor",target);
	return hyp_invoke(&data);
}

int hyp_call_jump_virt(
	uint64_t virt_target,bool light,
	uint64_t a0,uint64_t a1,uint64_t a2,
	uint64_t a3,uint64_t a4,uint64_t a5
){
	uintn_t phys=mm_virt_to_phys(virt_target);
	if(unlikely(phys==UINTN_MAX))RET(ERANGE);
	return hyp_call_jump(phys,light,a0,a1,a2,a3,a4,a5);
}
