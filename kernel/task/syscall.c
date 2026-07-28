/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * System call dispatch
 *
 */

// esr.h before context.h: it is what gives cpu_context its decoded esr view
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<reference/esr.h>
#include<context.h>
#include"task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "syscall: "
#include<stdio.h>
#include<platform.h>
#include<context.h>
// sections.h has to come first, initdata.h only defines INITDATA with it
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/syscall.h>
#include<kernel/elf_load.h>
#include<config.h>

static uint64_t syscalls=0;

uint64_t syscall_count(void){
	return syscalls;
}

// the address space of the calling task, NULL when it has none
static mm_struct*current_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

// ---------------------------------------------------------------- process

static intn_t sys_exit(uintn_t code,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	log_debug("task exiting with code %d",(int)code);
	// never comes back, the task is off the run queue for good
	task_exit((int)code);
	return 0;
}

static intn_t sys_getpid(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=task_current();
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	return t?(intn_t)t->pid:-ESRCH;
}

static intn_t sys_sched_yield(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	task_yield();
	return 0;
}

/*
 * The userspace libc probes this and reads -ENOSYS as "this is Linux", so
 * answering anything else is what tells it otherwise. It reports the kernel
 * version so a program can tell which kernel it landed on.
 */
static intn_t sys_kernel_ident(uintn_t buf,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	static const char ident[]="kernel "CONFIG_VERSION;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(buf&&len>0){
		if(!(mm=current_mm()))return -EFAULT;
		if(len>sizeof(ident))len=sizeof(ident);
		if(mm_copy_to_user(mm,buf,ident,len)!=0)return -EFAULT;
	}
	return (intn_t)sizeof(ident);
}

// ---------------------------------------------------------------- memory

static intn_t sys_brk(uintn_t addr,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	uintn_t old,want;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	/*
	 * The break starts just above the highest loaded segment, which the
	 * ELF loader recorded. A zero argument is the usual "where is it now"
	 * query every allocator makes first.
	 */
	old=mm->brk_end;
	if(addr==0)return (intn_t)old;
	want=round_up(addr,PAGE_SIZE);
	if(want<mm->brk_start)return (intn_t)old;
	if(want>old){
		if(mm_map_area(
			mm,old,want-old,VM_READ|VM_WRITE,
			VM_PRIVATE|VM_ANON,NULL,0
		)!=0)return (intn_t)old;
	}else if(want<old)mm_unmap_area(mm,want,old-want);
	mm->brk_end=want;
	return (intn_t)want;
}

// ---------------------------------------------------------------- files

/*
 * Only the three standard descriptors exist so far; there is no descriptor
 * table yet. Writes to stdout and stderr go to the kernel log, which is what
 * makes a user program's output visible at all.
 */
static intn_t sys_write(uintn_t fd,uintn_t buf,uintn_t len,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	char line[256];
	size_t done=0,chunk;
	(void)a3;(void)a4;(void)a5;
	if(fd!=1&&fd!=2)return -EBADF;
	if(len==0)return 0;
	if(!(mm=current_mm()))return -EFAULT;
	while(done<len){
		chunk=MIN(len-done,sizeof(line)-1);
		if(mm_copy_from_user(mm,line,buf+done,chunk)!=0)return -EFAULT;
		line[chunk]=0;
		// strip one trailing newline, the logger adds its own
		if(chunk>0&&line[chunk-1]=='\n')line[chunk-1]=0;
		log_printf(fd==2?LOG_ERROR:LOG_INFO,"%s",line);
		done+=chunk;
	}
	return (intn_t)len;
}

static intn_t sys_read(uintn_t fd,uintn_t buf,uintn_t len,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)buf;(void)len;(void)a3;(void)a4;(void)a5;
	// there is no input source yet, so stdin is always at end of file
	if(fd!=0)return -EBADF;
	return 0;
}

// ---------------------------------------------------------------- table

REGISTER_SYSCALL(write,SYS_write,"write",sys_write);
REGISTER_SYSCALL(read,SYS_read,"read",sys_read);
REGISTER_SYSCALL(exit,SYS_exit,"exit",sys_exit);
REGISTER_SYSCALL(exit_group,SYS_exit_group,"exit_group",sys_exit);
REGISTER_SYSCALL(getpid,SYS_getpid,"getpid",sys_getpid);
REGISTER_SYSCALL(sched_yield,SYS_sched_yield,"sched_yield",sys_sched_yield);
REGISTER_SYSCALL(brk,SYS_brk,"brk",sys_brk);
REGISTER_SYSCALL(kernel_ident,SYS_kernel_ident,"kernel_ident",sys_kernel_ident);

static const syscall_entry*lookup(uintn_t nr){
	FOREACH_INITDATA(INITDATA_SYSCALL,i){
		const syscall_entry*e=i.data->value;
		if(e&&e->number==nr)return e;
	}
	return NULL;
}

intn_t syscall_dispatch(
	uintn_t nr,
	uintn_t a0,uintn_t a1,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	intn_t r;
	const syscall_entry*e;
	syscalls++;
	if(unlikely(!(e=lookup(nr)))){
		log_debug("unknown syscall %"FMT_UN,nr);
		return -ENOSYS;
	}
	log_verbose(
		"%s(0x%"FMT_HN",0x%"FMT_HN",0x%"FMT_HN")",
		e->name,a0,a1,a2
	);
	r=e->fn(a0,a1,a2,a3,a4,a5);
	if(r<0)log_verbose("%s returned %"FMT_N,e->name,r);
	return r;
}

bool syscall_handle(cpu_context*ctx){
	cpu_context_aarch64*cpu;
	if(unlikely(!ctx||ctx->arch!=ARCH_ARM64))return false;
	cpu=&ctx->arm64;
	// only an SVC from aarch64 EL0 is a syscall
	if(cpu->esr_data.EC!=ESR_EC_SVC_AARCH64)return false;
	/*
	 * ELR already points past the svc, unlike a BRK where the handler has
	 * to step over the instruction itself. Advancing it here would skip
	 * the instruction after the trap.
	 *
	 * Writing x0 is what returns the value: the exception epilogue
	 * reloads the general registers from this context immediately before
	 * the eret.
	 */
	cpu->x0=(uint64_t)syscall_dispatch(
		cpu->x8,cpu->x0,cpu->x1,cpu->x2,cpu->x3,cpu->x4,cpu->x5
	);
	return true;
}
