/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel reboot and power-off
 *
 */

#define TAG "reboot"
#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdbool.h>
#include<stddef.h>
#include<limits.h>
#include<string.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/reboot.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/core/panic.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/initdata.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include<platform.h>

struct reboot_notifier{
	uint64_t priority;
	kern_reboot_notify func;
	void*data;
};

static list_ext*reboot_notify=NULL;
static spinlock reboot_lock=spinlock_initiator;
static uint64_t reboot_exec=0;

/* After a panic the scheduler may be gone and interrupts masked: wait on the counter. */
static void reboot_spin_delay(unsigned seconds){
	uint64_t start=timer_read_milliseconds();
	if(!timer_read_freq())return;
	while(timer_read_milliseconds()-start<(uint64_t)seconds*1000U)cpu_relax();
}

int kern_reboot_with(kern_reboot_mode mode,const void*arg,size_t len){
	list_ext*l,*f;
	uint64_t cp,np=0;
	kern_reboot_notify_data d;
	bool panicking=kern_panic_in_progress();
	if(unlikely((arg==NULL)==(len>0)))RET(EINVAL);
	if(unlikely(reboot_exec))RET(EBUSY);
	reboot_exec=1;
	switch(mode){
		case REBOOT_REBOOT_COLD:
		case REBOOT_REBOOT_WARM:
			if(len)log_alert("Rebooting with '%.*s'...",(int)MIN(len,(size_t)INT_MAX),(const char*)arg);
			else log_alert("Rebooting...");
		break;
		case REBOOT_POWER_OFF:
			log_alert("Powering off...");
		break;
		case REBOOT_HALT:
			log_alert("System halted");
		break;
		default:RET(ENOTSUP);
	}
	log_flush_sync();
	serial_drain_all();
	d.mode=mode,d.arg=arg,d.len=len;
	/* A panic inside a notifier registration must not deadlock its own reboot. */
	if(panicking){
		if(spinlock_trylock(&reboot_lock)!=0){
			log_emerg("reboot notifiers are locked, waiting for the watchdog");
			kernel_running=false;
			cpu_freeze();
		}
	}else spinlock_lock(&reboot_lock);
	if((f=list_first_ext(reboot_notify)))do{
		cp=np,l=f;
		do{
			LIST_DATA_DECLARE(n,l,struct reboot_notifier*);
			if(unlikely(!n||!n->func))continue;
			if(n->priority>cp&&(np==cp||np>n->priority))
				np=n->priority;
			if(n->priority!=cp)continue;
			d.priority=n->priority,d.data=n->data;
			n->func(&d);
		}while((l=list_next_ext(l)));
	}while(np!=cp);
	spinlock_unlock(&reboot_lock);
	kernel_running=false;
	if(mode==REBOOT_HALT)cpu_freeze();
	if(panicking)reboot_spin_delay(5);
	else sleep(5);
	/* A panicked kernel no longer feeds the watchdog, which resets the SoC from here. */
	log_emerg("Reboot call failed");
	cpu_freeze();
	RET(0);
}

int kern_reboot(kern_reboot_mode mode){
	return kern_reboot_with(mode,NULL,0);
}

static bool notifier_cmp(list*l,void*d){
	struct reboot_notifier*n1=d;
	LIST_DATA_DECLARE(n2,l,struct reboot_notifier*);
	return n1&&n2&&memcmp(n1,n2,sizeof(struct reboot_notifier))==0;
}

int kern_reboot_notify_register(uint64_t priority,kern_reboot_notify func,void*data){
	int ret;
	struct reboot_notifier notifier;
	if(unlikely(!func))RET(EINVAL);
	notifier.priority=priority;
	notifier.func=func,notifier.data=data;
	spinlock_lock(&reboot_lock);
	if(likely(!list_search_one(
		(list*)reboot_notify,
		notifier_cmp,
		&notifier
	))){
		ret=list_obj_add_new_dup(
			&reboot_notify,
			&notifier,
			sizeof(notifier)
		);
		if(unlikely(ret==0&&errno!=0))ret=errno;
	}else ret=EEXIST;
	spinlock_unlock(&reboot_lock);
	RET(ret);
}

int kern_reboot_notify_unregister(uint64_t priority,kern_reboot_notify func,void*data){
	int ret;
	list_ext*l;
	struct reboot_notifier notifier;
	if(unlikely(!func))RET(EINVAL);
	notifier.priority=priority;
	notifier.func=func,notifier.data=data;
	spinlock_lock(&reboot_lock);
	l=(list_ext*)list_search_one(
		(list*)reboot_notify,
		notifier_cmp,
		&notifier
	);
	if(likely(l)){
		ret=list_obj_del(
			(list**)&reboot_notify,
			(list*)l,list_default_free
		);
		if(unlikely(ret==0&&errno!=0))ret=errno;
	}else ret=ENOENT;
	spinlock_unlock(&reboot_lock);
	RET(ret);
}

static unsigned reboot_timeout;
static char reboot_timeout_reason[CMDLINE_VALUE_MAX];
static spinlock reboot_timeout_lock=spinlock_initiator;
static wait_queue reboot_timeout_wait=wait_queue_initiator("reboot-timeout");

static int reboot_timeout_worker(void*data){
	uint64_t now,deadline=(uint64_t)reboot_timeout*1000U;
	size_t length=strnlen(reboot_timeout_reason,sizeof(reboot_timeout_reason));
	uintn_t flags;
	(void)data;
	flags=spinlock_lock_irqsave(&reboot_timeout_lock);
	while((now=timer_read_milliseconds())<deadline)
		(void)sched_handoff_wait(&reboot_timeout_wait,&reboot_timeout_lock,&flags,deadline-now);
	spinlock_unlock_irqrestore(&reboot_timeout_lock,flags);
	log_notice("reboot: %u seconds since boot elapsed",reboot_timeout);
	if(length)(void)kern_reboot_with(REBOOT_REBOOT_WARM,reboot_timeout_reason,length);
	else (void)kern_reboot(REBOOT_REBOOT_WARM);
	return 0;
}

static void reboot_timeout_start(void){
	task*worker;
	int r;
	if(!reboot_timeout)return;
	worker=task_create_kernel_ex("reboot-timeout",reboot_timeout_worker,NULL,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!worker)){
		log_err("reboot: cannot create timeout task: %s",strerror(errno?:ENOMEM));
		return;
	}
	if((r=task_start(worker))!=0){
		task_free(worker);
		log_err("reboot: cannot start timeout task: %s",strerror(r));
		return;
	}
	log_info("reboot: rebooting %u seconds after boot",reboot_timeout);
}

REGISTER_TASK_INIT(reboot_timeout_start);
REGISTER_EARLY_CMDLINE(reboot_timeout){
	.key="reboot_timeout=",
	.type=cmd_cb_unsigned,
	.target.ptr=&reboot_timeout,
	.val_len=sizeof(reboot_timeout),
	.min.uint32=0,
	.max.uint32=UINT32_MAX/1000U,
};
REGISTER_EARLY_CMDLINE(reboot_timeout_reason){
	.key="reboot_timeout_reason=",
	.type=cmd_cb_str,
	.target.ptr=reboot_timeout_reason,
	.val_len=sizeof(reboot_timeout_reason),
};
