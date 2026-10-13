/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<reference/esr.h>
#include<context.h>
#include"../task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "syscall: "
#include<stdio.h>
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>

#define SYSCALL_FAST_LIMIT 1024

static uint64_t syscalls;
static const syscall_entry*syscall_fast_table[SYSCALL_FAST_LIMIT];
static bool syscall_fast_ready;

uint64_t syscall_count(void){
	return syscalls;
}

static const syscall_entry*lookup_linear(uintn_t nr){
	FOREACH_INITDATA(INITDATA_SYSCALL,item){
		const syscall_entry*entry=item.data->value;
		if(entry&&entry->number==nr)return entry;
	}
	return NULL;
}

static void syscall_fast_init(void){
	FOREACH_INITDATA(INITDATA_SYSCALL,item){
		const syscall_entry*entry=item.data->value;
		if(entry&&entry->number<SYSCALL_FAST_LIMIT&&!syscall_fast_table[entry->number])syscall_fast_table[entry->number]=entry;
	}
	mem_barrier();
	syscall_fast_ready=true;
}
KERNEL_CONSTRUCTOR(syscall_fast_init);

static const syscall_entry*lookup(uintn_t nr){
	if(likely(syscall_fast_ready&&nr<SYSCALL_FAST_LIMIT))return syscall_fast_table[nr];
	return lookup_linear(nr);
}

intn_t syscall_dispatch(uintn_t nr,uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	intn_t result;
	const syscall_entry*entry;
	syscalls++;
	if(unlikely(!(entry=lookup(nr)))){
		log_debug("unknown syscall %"FMT_UN,nr);
		return -ENOSYS;
	}
	log_verbose("%s(0x%"FMT_HN",0x%"FMT_HN",0x%"FMT_HN")",entry->name,a0,a1,a2);
	result=entry->fn(a0,a1,a2,a3,a4,a5);
	if(result<0)log_verbose("%s returned %"FMT_N,entry->name,result);
	return result;
}
