/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<context.h>
#include"../task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "syscall: "
#include<stdio.h>
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/syscall.h>
#include<kernel/task/signal.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>

#define SYSCALL_FAST_LIMIT 1024

/*
 * This kernel's own calls start at 65536 (see syscall.h), well past the
 * Linux numbers, and some of them are hot paths. A second small table keeps
 * them off the linear scan.
 */
#define SYSCALL_CUSTOM_BASE 65536
#define SYSCALL_CUSTOM_COUNT 256

static uint64_t syscalls;
static const syscall_entry*syscall_fast_table[SYSCALL_FAST_LIMIT];
static const syscall_entry*syscall_custom_table[SYSCALL_CUSTOM_COUNT];
static bool syscall_fast_ready;
/* A registered number fits neither table, so misses still need the scan. */
static bool syscall_has_outliers;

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

static const syscall_entry*lookup_internal(uintn_t nr){
	FOREACH_INITDATA(INITDATA_SYSCALL_INTERNAL,item){
		const syscall_entry*entry=item.data->value;
		if(entry&&entry->number==nr)return entry;
	}
	return NULL;
}

static void syscall_fast_init(void){
	FOREACH_INITDATA(INITDATA_SYSCALL,item){
		const syscall_entry*entry=item.data->value,**slot;
		if(!entry)continue;
		if(entry->number<SYSCALL_FAST_LIMIT)slot=&syscall_fast_table[entry->number];
		else if(entry->number-SYSCALL_CUSTOM_BASE<SYSCALL_CUSTOM_COUNT&&entry->number>=SYSCALL_CUSTOM_BASE)
			slot=&syscall_custom_table[entry->number-SYSCALL_CUSTOM_BASE];
		else{
			syscall_has_outliers=true;
			continue;
		}
		// the linear scan picks the first one too, so keep that behaviour
		if(*slot)log_warning("%s and %s share number %"FMT_UN,(*slot)->name,entry->name,entry->number);
		else *slot=entry;
	}
	mem_barrier();
	syscall_fast_ready=true;
}
KERNEL_CONSTRUCTOR(syscall_fast_init);

static const syscall_entry*lookup(uintn_t nr){
	if(unlikely(!syscall_fast_ready))return lookup_linear(nr);
	if(likely(nr<SYSCALL_FAST_LIMIT))return syscall_fast_table[nr];
	if(nr>=SYSCALL_CUSTOM_BASE&&nr-SYSCALL_CUSTOM_BASE<SYSCALL_CUSTOM_COUNT)
		return syscall_custom_table[nr-SYSCALL_CUSTOM_BASE];
	return syscall_has_outliers?lookup_linear(nr):NULL;
}

#define SYSCALL_RESTART_YIELDS 64

/*
 * Run an entry and restart it while a pathname lookup reports that an active
 * mount move blocked it. No filesystem locks are held here. Entries that can
 * have observable side effects before a later lookup opt out of restarting.
 */
static intn_t syscall_run(
	const syscall_entry*entry,
	uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	task*current=task_current();
	bool saved_active=current?current->mount_restart_active:false;
	bool saved_pending=current?current->mount_restart_pending:false;
	unsigned saved_block=current?current->mount_restart_block:0;
	unsigned restart_yields=0;
	uint64_t restart_deadline=0;
	fs_mount_restart_action action;
	intn_t result=-EAGAIN;
	if(current){
		current->mount_restart_active=entry->restart_safe;
		current->mount_restart_pending=false;
		current->mount_restart_block=0;
	}
	for(;;){
		if(current)current->mount_restart_pending=false;
		result=entry->fn(a0,a1,a2,a3,a4,a5);
		if(!current||!current->mount_restart_pending)break;
		if(!entry->restart_safe||result!=-EAGAIN){
			current->mount_restart_pending=false;
			break;
		}
		if(signal_pending_fatal(current)){
			current->mount_restart_pending=false;
			result=-EINTR;
			break;
		}
		current->mount_restart_pending=false;
		action=filesystem_mount_restart_retry(&restart_deadline);
		if(action==FS_MOUNT_RESTART_WAITED)continue;
		if(action==FS_MOUNT_RESTART_EXPIRED){
			result=-EAGAIN;
			break;
		}
		if(++restart_yields>=SYSCALL_RESTART_YIELDS){
			result=-EAGAIN;
			break;
		}
		task_yield();
	}
	if(current){
		current->mount_restart_active=saved_active;
		current->mount_restart_pending=saved_pending;
		current->mount_restart_block=saved_block;
	}
	return result;
}

intn_t syscall_dispatch(uintn_t nr,uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	intn_t result;
	const syscall_entry*entry;
	syscalls++;
	if(unlikely(!(entry=lookup(nr)))){
		/*
		 * A caller that asked to end must not be told there is no such
		 * call: it would go on in user mode after its exit, as if the
		 * call had returned. Whichever way the table is reached, ending
		 * the caller is what these two numbers mean.
		 */
		if(nr==SYS_exit)task_exit((int)a0);
		if(nr==SYS_exit_group)task_exit_group((int)a0);
		log_debug("unknown syscall %"FMT_UN,nr);
		return -ENOSYS;
	}
	log_verbose("%s(0x%"FMT_HN",0x%"FMT_HN",0x%"FMT_HN")",entry->name,a0,a1,a2);
	result=syscall_run(entry,a0,a1,a2,a3,a4,a5);
	/*
	 * Ending the caller never comes back to the syscall it came in by. If
	 * one of these did, the task would resume in user mode after asking to
	 * end: say so where it happened rather than let it fault somewhere else.
	 */
	if(unlikely(nr==SYS_exit||nr==SYS_exit_group))panic(
		"%s returned to task %"FMT_64" (%s)",
		entry->name,(int64_t)(task_current()?task_current()->pid:0),
		(task_current()&&task_current()->name)?task_current()->name:"(unnamed)"
	);
	if(result<0)log_verbose("%s returned %"FMT_N,entry->name,result);
	return result;
}

intn_t syscall_dispatch_internal(uintn_t nr,uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	const syscall_entry*entry=lookup_internal(nr);
	intn_t result;
	syscalls++;
	if(unlikely(!entry)){
		log_debug("unknown internal syscall %"FMT_UN,nr);
		return -ENOSYS;
	}
	log_verbose("%s(0x%"FMT_HN",0x%"FMT_HN",0x%"FMT_HN")",entry->name,a0,a1,a2);
	result=syscall_run(entry,a0,a1,a2,a3,a4,a5);
	if(result<0)log_verbose("%s returned %"FMT_N,entry->name,result);
	return result;
}
