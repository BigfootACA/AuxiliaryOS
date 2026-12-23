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
#include<kernel/time/timer.h>
#include<kernel/video/console.h>
#include<platform.h>
#include"panic-private.h"

weak_func bool arch_panic_counter_get(uint64_t*frequency){
	(void)frequency;
	return false;
}

weak_func uint64_t arch_panic_counter_read(void){
	return 0;
}

weak_func bool arch_reset_fallback_supported(void){
	return false;
}

weak_func bool arch_reset_fallback(void){
	return false;
}

/*
 * Seconds a panic waits before rebooting, so the report can be read; 0 keeps
 * the CPU frozen for inspection and a negative value reboots at once.
 */
#define PANIC_REBOOT_DEFAULT 10

cpu_context last_crash;
uintn_t panic_cpu=UINTN_MAX;
volatile bool panic_stop=false;
char panic_reason[PAGE_SIZE]={0};
static int panic_reboot=PANIC_REBOOT_DEFAULT;
/* Reason handed to the reboot notifiers, such as "bootloader"; empty for a plain reboot. */
static char panic_reboot_reason[CMDLINE_VALUE_MAX];
static bool stack_chk_panic=true;
#ifdef CONFIG_FULL_SELFTEST
static bool panic_test_forced;

void kern_panic_test_force(bool active){
	__atomic_store_n(&panic_test_forced,active,__ATOMIC_RELEASE);
}
#endif

bool kern_panic_in_progress(void){
#ifdef CONFIG_FULL_SELFTEST
	if(__atomic_load_n(&panic_test_forced,__ATOMIC_ACQUIRE))return true;
#endif
	return __atomic_load_n(&panic_cpu,__ATOMIC_ACQUIRE)!=UINTN_MAX;
}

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
REGISTER_EARLY_CMDLINE(panic_reboot_reason){
	.key="panic_reboot_reason=",
	.type=cmd_cb_str,
	.target.ptr=panic_reboot_reason,
	.val_len=sizeof(panic_reboot_reason),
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

/*
 * The scheduler cannot be trusted once a CPU has panicked, and the panic may
 * have come with interrupts masked, so the delay spins on the counter.
 */
static void panic_delay(unsigned seconds){
	uint64_t frequency=timer_read_freq(),cycles;
	if(frequency){
		log_emerg("reboot in %u seconds...",seconds);
		log_flush_all();
		cycles=kernel_panic_wait_cycles(seconds,frequency);
		(void)kernel_panic_wait_counter(timer_read_tick,frequency,cycles);
		return;
	}
	if(arch_panic_counter_get(&frequency)&&frequency){
		log_emerg(
			"no clocksource, reboot in %u seconds on the architecture counter",
			seconds
		);
		log_flush_all();
		cycles=kernel_panic_wait_cycles(seconds,frequency);
		(void)kernel_panic_wait_counter(arch_panic_counter_read,frequency,cycles);
		return;
	}
	log_emerg("no clocksource or architecture counter, rebooting immediately");
	log_flush_all();
}

uint64_t kernel_panic_wait_cycles(unsigned seconds,uint64_t frequency){
	if(!frequency)return 0;
	if(seconds>UINT64_MAX/frequency)return UINT64_MAX;
	return (uint64_t)seconds*frequency;
}

bool kernel_panic_reboot_requested(int seconds){
	return seconds!=0;
}

bool kernel_panic_delay_requested(int seconds){
	return seconds>0;
}

bool kernel_panic_reboot_reset_needed(int error){
	return error==EBUSY;
}

bool kernel_panic_wait_counter(
	panic_counter_read read,uint64_t frequency,uint64_t cycles
){
	uint64_t start;
	if(!read||!frequency||!cycles)return false;
	start=read();
	while(read()-start<cycles)cpu_relax();
	return true;
}

static noreturn void panic_do_reboot(void){
	size_t length=strnlen(panic_reboot_reason,sizeof(panic_reboot_reason));
	int r;
	/* panic_stop also freezes this CPU's locks; peers are already halted. */
	if(kernel_panic_delay_requested(panic_reboot))
		panic_delay((unsigned)panic_reboot);
	if(length)r=kern_reboot_with(REBOOT_REBOOT_WARM,panic_reboot_reason,length);
	else r=kern_reboot(REBOOT_REBOOT_WARM);
	log_emerg("panic reboot failed: %s",strerror(r));
	if(kernel_panic_reboot_reset_needed(r)){
		log_emerg("reboot already in progress, requesting an architecture reset");
		log_flush_all();
		if(arch_reset_fallback_supported()&&arch_reset_fallback())
			log_emerg("architecture reset returned");
	}
	log_flush_all();
	panic_freeze_all();
}

static void panic_print_reason(const char*reason){
	log_print(LOG_EMERG,reason);
}

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
void kern_panic_test_print(const char*reason){
	panic_print_reason(reason);
}
#endif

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
		panic_print_reason(panic_reason);
		if(stack)stack_backtrace_print(LOG_EMERG,skip+1);
		log_feature_enable(LOG_FEATURE_FAST_FLUSH);
		log_flush_all();
		/* Last: the report is already out if drawing it goes wrong. */
		screen_console_panic(panic_reason);
		kernel_running=false;
		if(kernel_panic_reboot_requested(panic_reboot))panic_do_reboot();
		log_print(LOG_EMERG,"freeze cpu...");
	}else if(kernel_panic_reboot_requested(panic_reboot))panic_do_reboot();
	panic_freeze_all();
}

noreturn void vpanic(int skip,bool stack,const char*fmt,va_list va){
	uintn_t self,owner=UINTN_MAX;
	cpu_disable_interrupt();
	self=cpu_get_number();
	/* The first CPU prints diagnostics; recursive entries stop immediately. */
	if(likely(__atomic_compare_exchange_n(&panic_cpu,&owner,self,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))){
		kernel_panic_stop_peers();
		kern_panic_notify_all(KERN_PANIC_EVENT_PANICKED);
		panic_internal(skip+1,stack,fmt,va);
	}
	if(owner!=self)kernel_panic_stop_this_cpu();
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
