/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Memory management self test
 *
 * Enable with mm_selftest=1 on the kernel command line.
 *
 */

#define TAG "mm-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<readable.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>

static size_t passed=0,failed=0;

static void check(bool ok,const char*what){
	if(ok){
		passed++;
		log_debug("pass: %s",what);
		return;
	}
	failed++;
	log_error("FAIL: %s",what);
}

static void test_alloc(void){
	void*a;
	// a zero sized request has no valid answer here, it must be rejected
	check(mm_mem_alloc(0)==NULL,"mm_mem_alloc(0) rejected");
	/*
	 * These used to wrap when the memdesc overhead was added before the
	 * size was validated, which let the trailing magic be written far
	 * outside the block and corrupt the neighbouring tlsf header.
	 */
	check(mm_mem_alloc(SIZE_MAX)==NULL,"mm_mem_alloc(SIZE_MAX) rejected");
	check(mm_mem_alloc(SIZE_MAX-10)==NULL,"mm_mem_alloc(SIZE_MAX-10) rejected");
	check(mm_mem_alloc_align(PAGE_SIZE,SIZE_MAX-10)==NULL,"aligned overflow rejected");
	// round_up() only works for powers of two
	check(mm_mem_alloc_align(24,64)==NULL,"non power of two alignment rejected");
	check(mm_mem_alloc_align(0,64)==NULL,"zero alignment rejected");
	if((a=mm_mem_alloc(64))){
		memset(a,0xAB,64);
		mm_mem_free(a);
		check(true,"alloc/write/free 64 bytes");
	}else check(false,"alloc 64 bytes");
}

static void test_align(void){
	void*p;
	size_t align;
	for(align=8;align<=SIZE_64KB;align<<=1){
		if(!(p=mm_mem_alloc_align(align,align*2+7))){
			check(false,"aligned allocation");
			continue;
		}
		// the whole payload must be writable and the block must free cleanly
		memset(p,0x5A,align*2+7);
		check(((uintn_t)p%align)==0,"aligned allocation is aligned");
		mm_mem_free(p);
	}
}

static void test_free_null(void){
	// ISO C requires this to be a no-op, cleanup paths rely on it
	mm_mem_free(NULL);
	free(NULL);
	check(true,"free(NULL) is a no-op");
}

static void test_realloc(void){
	char*p;
	size_t i;
	bool kept=true;
	if(!(p=mm_mem_alloc(64))){
		check(false,"realloc: initial allocation");
		return;
	}
	for(i=0;i<64;i++)p[i]=(char)(i+1);
	// growing must preserve the old contents
	if(!(p=mm_mem_realloc(p,256))){
		check(false,"realloc: grow");
		return;
	}
	for(i=0;i<64;i++)if(p[i]!=(char)(i+1))kept=false;
	check(kept,"realloc grow keeps contents");
	// shrinking must preserve the surviving prefix
	if(!(p=mm_mem_realloc(p,32))){
		check(false,"realloc: shrink");
		return;
	}
	kept=true;
	for(i=0;i<32;i++)if(p[i]!=(char)(i+1))kept=false;
	check(kept,"realloc shrink keeps prefix");
	check(mm_mem_realloc(p,0)==NULL,"realloc to zero frees");
	p=mm_mem_realloc(NULL,32);
	check(p!=NULL,"realloc(NULL) allocates");
	if(p)mm_mem_free(p);
}

static void test_phy_map(void){
	memory_map item;
	bool found;
	// the reserved page at address zero is always present
	found=mm_lookup_phy_map_item(&item,0);
	check(found&&item.type==MEM_RESERVED,"lookup finds the nullptr guard page");
	found=mm_lookup_phy_map_item(&item,PAGE_SIZE-1);
	check(found&&item.type==MEM_RESERVED,"lookup finds the last byte of a range");
	// nothing is mapped at the very top of the physical address space
	check(
		!mm_lookup_phy_map_item(&item,PHY_ADDR_MAX&~(PAGE_SIZE-1)),
		"lookup misses an unmapped address"
	);
	check(mm_get_phy_map_count()>0,"physical map is not empty");
	check(
		mm_get_phy_type_size(MEM_HEAP)>=MIN_MEMORY,
		"heap type covers at least the minimum memory"
	);
}

static void test_usage(void){
	void*a;
	size_t before,after,freed;
	before=mm_get_heap_usage();
	if(!(a=mm_mem_alloc(4096))){
		check(false,"usage: allocation");
		return;
	}
	after=mm_get_heap_usage();
	mm_mem_free(a);
	freed=mm_get_heap_usage();
	// sample all three before logging: the logger allocates too
	check(after>before,"heap usage grows on allocation");
	check(freed==before,"heap usage shrinks back on free");
}

void mm_self_test(void){
	char total[64],usage[64];
	passed=0,failed=0;
	log_info("=== memory management self test start ===");
	// one buffer per conversion, readable_float() returns its argument
	log_info(
		"heap %s total, %s in use",
		readable_float(total,mm_get_heap_size()),
		readable_float(usage,mm_get_heap_usage())
	);
	test_alloc();
	test_align();
	test_free_null();
	test_realloc();
	test_phy_map();
	test_usage();
	log_info(
		"=== memory management self test done: %"FMT_S" passed, %"FMT_S" failed ===",
		passed,failed
	);
}
