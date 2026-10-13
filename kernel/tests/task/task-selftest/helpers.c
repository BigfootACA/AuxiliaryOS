/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "schedtest"
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include"task-selftest-private.h"

static spinlock counter_lock=spinlock_initiator;
static int counter=0;
int passed=0,failed=0;

void check(bool ok,const char*what){
	if(ok){
		passed++;
		log_debug("pass: %s",what);
		return;
	}
	failed++;
	log_error("FAIL: %s",what);
}

static int bump_counter(void){
	int v;
	spinlock_lock(&counter_lock);
	v=++counter;
	spinlock_unlock(&counter_lock);
	return v;
}

int read_counter(void){
	int v;
	spinlock_lock(&counter_lock);
	v=counter;
	spinlock_unlock(&counter_lock);
	return v;
}

bool wait_task_gone(pid_t pid,uint64_t timeout_ms){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	while(task_find(pid)){
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
	return true;
}

int worker_yield(void*arg){
	int n=(int)(intptr_t)arg;
	for(int i=0;i<5;i++){
		log_info("yield worker %d round %d counter %d",n,i,bump_counter());
		task_yield();
	}
	return n*10;
}
