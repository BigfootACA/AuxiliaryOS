/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel crash process
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdarg.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<limits.h>
#include<string.h>
#include<kernel/core/log.h>
#include<value.h>
#include<kernel/task/context.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/reboot.h>
#include<kernel/core/panic.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/debugging.h>
#include<platform.h>

cpu_context last_crash;
bool panic_happen=false;
volatile bool panic_stop=false;
char panic_reason[PAGE_SIZE]={0};
static int panic_reboot=0;
static bool stack_chk_panic=true;

typedef struct panic_notifier panic_notifier;
struct panic_notifier{
	kern_panic_notify func;
	void*data;
	panic_notifier*next;
};

static spinlock panic_notify_lock=spinlock_initiator;
static panic_notifier*panic_notifiers;

int kern_panic_notify_register(kern_panic_notify func,void*data){
	panic_notifier*notifier;
	if(unlikely(!func))return EINVAL;
	if(unlikely(!(notifier=zalloc(sizeof(*notifier)))))return errno?:ENOMEM;
	notifier->func=func,notifier->data=data;
	spinlock_lock(&panic_notify_lock);
	for(panic_notifier*it=panic_notifiers;it;it=it->next)
		if(it->func==func&&it->data==data){
			spinlock_unlock(&panic_notify_lock);
			free(notifier);
			return EEXIST;
		}
	notifier->next=panic_notifiers;
	panic_notifiers=notifier;
	spinlock_unlock(&panic_notify_lock);
	return 0;
}

int kern_panic_notify_unregister(kern_panic_notify func,void*data){
	panic_notifier**at,*notifier;
	if(unlikely(!func))return EINVAL;
	spinlock_lock(&panic_notify_lock);
	for(at=&panic_notifiers;*at;at=&(*at)->next)
		if((*at)->func==func&&(*at)->data==data)break;
	if(!*at){
		spinlock_unlock(&panic_notify_lock);
		return ENOENT;
	}
	notifier=*at,*at=notifier->next;
	spinlock_unlock(&panic_notify_lock);
	free(notifier);
	return 0;
}

void kern_panic_notify_all(unsigned event){
	panic_notifier*notifier;
	if(!event||spinlock_trylock(&panic_notify_lock)!=0)return;
	for(notifier=panic_notifiers;notifier;notifier=notifier->next)
		if(notifier->func)notifier->func(notifier->data,event);
	spinlock_unlock(&panic_notify_lock);
}
REGISTER_EARLY_CMDLINE(panic){
	.key="panic=",
	.type=cmd_cb_signed,
	.target.i=&panic_reboot,
	.val_len=sizeof(panic_reboot),
	.max.i=INT_MAX,
	.min.i=-1,
};
REGISTER_EARLY_CMDLINE(stack_chk){
	.key="stackchk=",
	.type=cmd_cb_bool,
	.target.boolean=&stack_chk_panic,
	.val_len=sizeof(stack_chk_panic),
};

static noreturn void panic_freeze_all(void){
	kernel_running=false;
	__atomic_store_n(&panic_stop,true,__ATOMIC_RELEASE);
	/* Wake CPUs parked in wfe so spin waiters observe panic_stop. */
	cpu_send();
	cpu_freeze();
}

static noreturn void panic_internal(int skip,bool stack,const char*fmt,va_list va){
	log_feature_disable(LOG_FEATURE_FAST_FLUSH);
	memzero(panic_reason,sizeof(panic_reason));
	strcpy(panic_reason,"PANIC: ");
	if(fmt)vsnlprintf(
		panic_reason,
		sizeof(panic_reason)-1,
		fmt,va
	);
	else strlcat(
		panic_reason,
		"Unknown panic",
		sizeof(panic_reason)-1
	);
	if(mm_heap_is_initialized()){
		log_print(LOG_EMERG,panic_reason);
		if(stack)stack_backtrace_print(LOG_EMERG,skip+1);
		log_feature_enable(LOG_FEATURE_FAST_FLUSH);
		log_flush_all();
		kernel_running=false;
		if(panic_reboot>0){
			log_emerg("reboot in %d seconds...",panic_reboot);
			sleep(panic_reboot);
			kern_reboot(REBOOT_REBOOT_COLD);
		}else log_print(LOG_EMERG,"freeze cpu...");
	}
	panic_freeze_all();
}

noreturn void vpanic(int skip,bool stack,const char*fmt,va_list va){
	/* The first CPU prints diagnostics; recursive entries stop immediately. */
	if(likely(!panic_happen)){
		panic_happen=true;
		mem_barrier();
		kern_panic_notify_all(KERN_PANIC_EVENT_PANICKED);
		panic_internal(skip+1,stack,fmt,va);
	}
	arch_set_boot_status(BOOT_STATUS_REC_PANIC);
	panic_freeze_all();
}

noreturn void panic(const char*fmt,...){
	va_list va;
	va_start(va,fmt);
	vpanic(1,true,fmt,va);
	va_end(va);
}

noreturn void panic_advance(int skip,bool stack,const char*fmt,...){
	va_list va;
	va_start(va,fmt);
	vpanic(skip+1,stack,fmt,va);
	va_end(va);
}

void*__stack_chk_guard;
weak_func noreturn void __stack_chk_fail(void){
	panic("Kernel space stack smashing detected");
}

weak_func noreturn void abort(void){
	panic("Kernel space abort error");
}
