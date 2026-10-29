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
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include"cache-range.h"
#include"cache-policy.h"

extern void arm64_cache_wb_inv_range(uintn_t first,uintn_t end,uintn_t line,bool complete);
extern void arm64_cache_wb_range(uintn_t first,uintn_t end,uintn_t line,bool complete);
extern void arm64_cache_inv_range(uintn_t first,uintn_t end,uintn_t line,bool complete);

/*
 * CTR_EL0 as the whole system sees it. A hypervisor may trap every read of
 * the register, and the page table code maintains a line per descriptor it
 * writes, so it is read once per CPU and folded in here: the smallest line
 * sizes, IDC/DIC only where every CPU reports them, and a sticky software
 * aliasing flag if any CPU is not PIPT. Bit 31 is RES1, so a folded value
 * is never zero.
 *
 * Folding takes an exclusive access, which memory with the MMU off does not
 * support, so a CPU notes itself only once its MMU is on. Until the boot CPU
 * has, every call reads the register.
 */
static uintn_t cache_type;

void arm_cache_type_note(void){
	uintn_t own=arm_read_cache_info(),old=__atomic_load_n(&cache_type,__ATOMIC_RELAXED);
	while(!__atomic_compare_exchange_n(&cache_type,&old,arm64_cache_type_fold(old,own),true,__ATOMIC_RELEASE,__ATOMIC_RELAXED));
	uint64_t saved,clidr,mmfr2,ccsidr=0;
	uintn_t flags=irq_save();
	asm volatile("mrs %0, csselr_el1":"=r"(saved));
	asm volatile("mrs %0, clidr_el1":"=r"(clidr));
	asm volatile("mrs %0, id_aa64mmfr2_el1":"=r"(mmfr2));
	unsigned kind=clidr&7U;
	if(kind==1||kind==3||kind==4){
		uint64_t selector=kind==4?0:1;
		asm volatile("msr csselr_el1, %1; isb; mrs %0, ccsidr_el1"
			:"=r"(ccsidr):"r"(selector):"memory");
	}
	asm volatile("msr csselr_el1, %0; isb"::"r"(saved):"memory");
	irq_restore(flags);
	bool wide=((mmfr2>>20)&15)!=0;
	log_info("exec-cache: mpidr=%#llx CTR_EL0=%#llx IDC=%u DIC=%u L1Ip=%u alias=%u system_alias=%u",
		(unsigned long long)arm_read_mpidr(),(unsigned long long)own,
		(unsigned)!!(own&CTR_IDC),(unsigned)!!(own&CTR_DIC),
		(unsigned)((own>>14)&3),(unsigned)arm64_icache_aliasing(own),
		(unsigned)!!(__atomic_load_n(&cache_type,__ATOMIC_ACQUIRE)&ICACHE_ALIASING));
	log_info("exec-cache: mpidr=%#llx CCSIDR_EL1=%#llx L1kind=%u CCIDX=%u way_bytes=%llu",
		(unsigned long long)arm_read_mpidr(),(unsigned long long)ccsidr,
		kind,(unsigned)((mmfr2>>20)&15),
		(unsigned long long)(kind==1||kind==3||kind==4?arm64_icache_way_size(ccsidr,wide):0));
}

static uintn_t cache_type_get(void){
	uintn_t type=__atomic_load_n(&cache_type,__ATOMIC_ACQUIRE);
	return likely(type)?type:arm64_cache_type_fold(0,arm_read_cache_info());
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
	/* A kernel VA cannot identify every user alias in a VIPT I-cache. */
	arm64_icache_op op=arm64_icache_invalidation(type);
	if(op==ARM64_ICACHE_ALL)asm volatile("ic ialluis\n\tdsb ish":::"memory");
	else if(op==ARM64_ICACHE_VA)do_cache(addr,len,arm_inv_ins_cache_to_pou_by_mva,ins_line());
	arm_ins_sync_barrier();
}

void cache_inv_data(void*addr,size_t len){
	mem_barrier();
	do_cache(addr,len,arm_inv_data_cache_by_mva,data_line());
}

void cache_wb_inv_data(void*addr,size_t len){
	mem_barrier();
	uintn_t line=data_line();
	uintn_t first,end;
	if(!arm64_cache_range_bounds(addr,len,line,&first,&end))return;
	arm64_cache_wb_inv_range(first,end,line,true);
}

void cache_wb_inv_ranges(const cache_range*ranges,size_t count){
	uintn_t line=data_line();
	mem_barrier();
	arm64_cache_batch(ranges,count,line,arm64_cache_wb_inv_range,arm_data_sync_barrier);
}

void cache_wb_ranges(const cache_range*ranges,size_t count){
	uintn_t line=data_line();
	mem_barrier();
	arm64_cache_batch(ranges,count,line,arm64_cache_wb_range,arm_data_sync_barrier);
}

void cache_inv_ranges(const cache_range*ranges,size_t count){
	uintn_t line=data_line();
	mem_barrier();
	arm64_cache_batch(ranges,count,line,arm64_cache_inv_range,arm_data_sync_barrier);
}

void cache_wb_data(void*addr,size_t len){
	mem_barrier();
	do_cache(addr,len,arm_clean_data_cache_by_mva,data_line());
}
