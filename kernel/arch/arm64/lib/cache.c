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
#include<stdbool.h>
#include<platform.h>
#include<kernel/mm/cache.h>
#include<kernel/core/kernel.h>

extern void arm64_cache_wb_inv_range(uintn_t first,uintn_t end,uintn_t line,bool complete);

#define CTR_IMINLINE 0xfUL
#define CTR_DMINLINE (0xfUL<<16)
#define CTR_IDC      (1UL<<28)
#define CTR_DIC      (1UL<<29)

/*
 * CTR_EL0 as the whole system sees it. A hypervisor may trap every read of
 * the register, and the page table code maintains a line per descriptor it
 * writes, so it is read once per CPU and folded in here: the smallest line
 * sizes, and IDC/DIC only where every CPU reports them. Bit 31 is RES1, so a
 * folded value is never zero.
 *
 * Folding takes an exclusive access, which memory with the MMU off does not
 * support, so a CPU notes itself only once its MMU is on. Until the boot CPU
 * has, every call reads the register.
 */
static uintn_t cache_type;

static uintn_t cache_type_fold(uintn_t sys,uintn_t own){
	if(!sys)return own;
	if((own&CTR_IMINLINE)<(sys&CTR_IMINLINE))sys=(sys&~CTR_IMINLINE)|(own&CTR_IMINLINE);
	if((own&CTR_DMINLINE)<(sys&CTR_DMINLINE))sys=(sys&~CTR_DMINLINE)|(own&CTR_DMINLINE);
	return sys&(own|~(CTR_IDC|CTR_DIC));
}

void arm_cache_type_note(void){
	uintn_t own=arm_read_cache_info(),old=__atomic_load_n(&cache_type,__ATOMIC_RELAXED);
	while(!__atomic_compare_exchange_n(&cache_type,&old,cache_type_fold(old,own),true,__ATOMIC_RELAXED,__ATOMIC_RELAXED));
}

static uintn_t cache_type_get(void){
	uintn_t type=__atomic_load_n(&cache_type,__ATOMIC_RELAXED);
	return likely(type)?type:arm_read_cache_info();
}

static uintn_t data_line(void){return 4<<((cache_type_get()&CTR_DMINLINE)>>16);}

static uintn_t ins_line(void){return 4<<(cache_type_get()&CTR_IMINLINE);}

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
	uintn_t type=cache_type_get();
	mem_barrier();
	/* IDC: data writes are already visible to instruction fetch at the PoU. */
	if(type&CTR_IDC)arm_data_sync_barrier();
	else do_cache(addr,len,arm_clean_data_cache_to_pou_by_mva,data_line());
	/* DIC: instruction fetch is coherent, there is no stale line to drop. */
	if(!(type&CTR_DIC))do_cache(addr,len,arm_inv_ins_cache_to_pou_by_mva,ins_line());
	arm_ins_sync_barrier();
}

void cache_inv_data(void*addr,size_t len){
	mem_barrier();
	do_cache(addr,len,arm_inv_data_cache_by_mva,data_line());
}

static bool cache_range_bounds(const void*addr,size_t len,uintn_t line,uintn_t*first,uintn_t*end){
	uintn_t start=(uintn_t)addr,limit;
	if(!len||len>UINTPTR_MAX-start)return false;
	limit=start+len;
	if(limit&(line-1U)){
		if(limit>UINTPTR_MAX-(line-1U))return false;
		limit=(limit+line-1U)&~(line-1U);
	}
	*first=start&~(line-1U),*end=limit;
	return *first<*end;
}

void cache_wb_inv_data(void*addr,size_t len){
	mem_barrier();
	uintn_t line=data_line();
	uintn_t first,end;
	if(!cache_range_bounds(addr,len,line,&first,&end))return;
	arm64_cache_wb_inv_range(first,end,line,true);
}

void cache_wb_inv_ranges(const cache_range*ranges,size_t count){
	uintn_t line=data_line();
	mem_barrier();
	for(size_t i=0;i<count;i++){
		uintn_t first,end;
		if(cache_range_bounds(ranges[i].addr,ranges[i].len,line,&first,&end))
			arm64_cache_wb_inv_range(first,end,line,false);
	}
	arm_data_sync_barrier();
}

void cache_inv_ranges(const cache_range*ranges,size_t count){
	uintn_t line=data_line();
	mem_barrier();
	for(size_t i=0;i<count;i++){
		uintn_t addr,end;
		if(!cache_range_bounds(ranges[i].addr,ranges[i].len,line,&addr,&end))continue;
		for(;addr<end;addr+=line)arm_inv_data_cache_by_mva(addr);
	}
	arm_data_sync_barrier();
}

void cache_wb_data(void*addr,size_t len){
	mem_barrier();
	do_cache(addr,len,arm_clean_data_cache_by_mva,data_line());
}
