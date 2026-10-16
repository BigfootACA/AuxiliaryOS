/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 cache management functions
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<platform.h>
#include<kernel/mm/cache.h>
#include<kernel/core/kernel.h>

extern void arm64_cache_wb_inv_range(uintn_t first,uintn_t end,uintn_t line);

typedef void(*line_op)(uintn_t);
static void do_cache(void*start,uintn_t len,line_op op,uintn_t line){
	uintn_t align=line-1,aligned,end=(uintn_t)start+len;
	aligned=(uintn_t)start-((uintn_t)start&align);
	while(aligned<end){
		op(aligned);
		aligned+=line;
	}
	arm_data_sync_barrier();
}

void cache_inv_ins(void*addr,size_t len){
	mem_barrier();
	do_cache(addr,len,arm_clean_data_cache_to_pou_by_mva,arm_data_cache_line_length());
	do_cache(addr,len,arm_inv_ins_cache_to_pou_by_mva,arm_ins_cache_line_length());
	arm_ins_sync_barrier();
}

void cache_inv_data(void*addr,size_t len){
	mem_barrier();
	do_cache(addr,len,arm_inv_data_cache_by_mva,arm_data_cache_line_length());
}

void cache_wb_inv_data(void*addr,size_t len){
	mem_barrier();
	uintn_t line=arm_data_cache_line_length();
	uintn_t first=(uintn_t)addr&~(line-1),end=(uintn_t)addr+len;
	arm64_cache_wb_inv_range(first,end,line);
}

void cache_wb_data(void*addr,size_t len){
	mem_barrier();
	do_cache(addr,len,arm_clean_data_cache_by_mva,arm_data_cache_line_length());
}
