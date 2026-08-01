/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 Hypvervisor call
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
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/memory.h>
#include<reference/current_el.h>
#include<reference/id_aa64pfr0.h>
#include<hyp.h>

int hyp_call_jump(
	uint64_t target,bool light,
	uint64_t a0,uint64_t a1,uint64_t a2,
	uint64_t a3,uint64_t a4,uint64_t a5
){
	errno=0;
	hyp_call_data data;
	memzero(&data,sizeof(data));
	data.req.id=light?HYP_CALL_JUMP_LIGHT:HYP_CALL_JUMP;
	data.req.arg[0]=target;
	data.req.arg[1]=a0,data.req.arg[2]=a1;
	data.req.arg[3]=a2,data.req.arg[4]=a3;
	data.req.arg[5]=a4,data.req.arg[6]=a5;
	log_notice("jump to 0x%"FMT_HN" via hypervisor",target);
	if(!hyp_call(&data))EXRET(ENOTSUP);
	return data.res.error;
}

int hyp_call_jump_virt(
	uint64_t virt_target,bool light,
	uint64_t a0,uint64_t a1,uint64_t a2,
	uint64_t a3,uint64_t a4,uint64_t a5
){
	errno=0;
	hyp_call_data data;
	memzero(&data,sizeof(data));
	uintn_t phys=mm_virt_to_phys(virt_target);
	if(phys==UINT64_MAX)EXRET(ERANGE);
	return hyp_call_jump(phys,light,a0,a1,a2,a3,a4,a5);
}
