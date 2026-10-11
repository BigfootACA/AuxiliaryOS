/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/reboot.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/interaction/input/input.h>

static spinlock input_power_lock=spinlock_initiator;
static wait_queue input_power_wait=wait_queue_initiator("input-power");
static mutex input_power_init_lock=mutex_initiator("input-power-init");
static task*input_power_task;
static bool input_power_pending;

static int input_power_worker(void*data){
	uintn_t flags;
	(void)data;
	for(;;){
		flags=spinlock_lock_irqsave(&input_power_lock);
		while(!input_power_pending)
			(void)sched_handoff_wait(&input_power_wait,&input_power_lock,&flags,0);
		input_power_pending=false;
		spinlock_unlock_irqrestore(&input_power_lock,flags);
		(void)kern_reboot(REBOOT_POWER_OFF);
	}
	return 0;
}

static void input_power_event(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	bool wake=false;
	uintn_t flags;
	(void)dev,(void)data;
	if(type!=EV_KEY||code!=KEY_POWER||value!=1)return;
	flags=spinlock_lock_irqsave(&input_power_lock);
	if(!input_power_pending)input_power_pending=true,wake=true;
	spinlock_unlock_irqrestore(&input_power_lock,flags);
	if(wake)(void)wait_queue_wake(&input_power_wait);
}

static bool input_power_match(input_dev*dev,void*data){
	(void)data;
	return input_test_capability(dev,EV_KEY,KEY_POWER);
}

static input_handler input_power_handler={
	.match=input_power_match,
	.event=input_power_event,
};

int input_power_policy_init(void){
	task*worker;
	int r;
	if((r=mutex_lock(&input_power_init_lock))!=0)return r;
	if(!input_power_task){
		worker=task_create_kernel_ex(
			"input-power",input_power_worker,NULL,TASK_PRIORITY_DEFAULT,false
		);
		if(unlikely(!worker)){
			r=errno?:ENOMEM;
			goto done;
		}
		if((r=task_start(worker))!=0){
			task_free(worker);
			goto done;
		}
		input_power_task=worker;
	}
	r=input_register_handler(&input_power_handler);
done:
	mutex_unlock(&input_power_init_lock);
	return r;
}
