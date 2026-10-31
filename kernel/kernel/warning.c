/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel warning process
 *
 */

#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdbool.h>
#include<stdarg.h>
#include<stddef.h>
#include<stdio.h>
#include<limits.h>
#include<string.h>
#include<kernel/core/log.h>
#include<value.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/debugging.h>
#include<kernel/core/irq.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/cpu.h>

static bool panic_on_warn=false;
static unsigned might_sleep_warnings;

REGISTER_EARLY_CMDLINE(panic_on_warn){
	.key="panic_on_warn=",
	.type=cmd_cb_bool,
	.target.boolean=&panic_on_warn,
	.val_len=sizeof(panic_on_warn),
};

static void warning_int(int skip,bool stack,const char*fmt,va_list va){
	char*str=NULL;
	if(fmt){
		vasprintf(&str,fmt,va);
		if(str){
			log_alert("WARNING: Unexpected kernel behavior: %s",str);
			free(str);
		}
	}
	if(stack)stack_backtrace_print(LOG_EMERG,skip+1);
	PANIC_IF(panic_on_warn,"Unexpected kernel behavior");
}

void vwarning(int skip,bool stack,const char*fmt,va_list va){
	int e=errno;
	static bool in_warn[CPU_MAX_COUNT];
	static bool in_warn_fallback;
	uintn_t cpu=cpu_get_number();
	bool*active=cpu<CPU_MAX_COUNT?&in_warn[cpu]:&in_warn_fallback;
	if(*active)return;
	*active=true;
	if(unlikely(!mm_heap_is_initialized()))
		vpanic(skip+1,stack,fmt,va);
	warning_int(skip+1,stack,fmt,va);
	*active=false;
	errno=e;
}

#if defined(CONFIG_DEBUG_ATOMIC_SLEEP)
__attribute__((noinline)) void might_sleep(void){
	cpu*c=cpu_get_current();
	if(!sched_is_enabled())return;
	if(!c||c->atomic_depth||c->irq_save_depth||c->irq_frame){
		__atomic_add_fetch(&might_sleep_warnings,1,__ATOMIC_RELAXED);
		warning("might_sleep called from atomic context");
		asm volatile("":::"memory");
	}
}
#else
void might_sleep(void){}
#endif

unsigned might_sleep_warning_count(void){return __atomic_load_n(&might_sleep_warnings,__ATOMIC_RELAXED);}

void warning(const char*fmt,...){
	int e=errno;
	va_list va;
	va_start(va,fmt);
	vwarning(1,true,fmt,va);
	va_end(va);
	errno=e;
}
