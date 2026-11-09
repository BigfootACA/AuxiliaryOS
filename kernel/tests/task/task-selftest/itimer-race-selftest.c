/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

static int worker(void*arg){
	(void)arg;
	task_msleep(2);
	return 0;
}

static void fire(ktimer*timer){
	task*t=container_of(timer,task,itimer);
	task_msleep(1);
	spinlock_lock_irqsave(&t->itimer_lock);
	if(t->itimer_interval)
		ktimer_arm(timer,timer_read_milliseconds()+1);
	else
		t->itimer_armed=false;
	spinlock_unlock_irqrestore(&t->itimer_lock,0);
}

static int run(void){
	task*task=task_create_kernel_ex("itimer-race",worker,NULL,
		TASK_PRIORITY_DEFAULT,false);
	if(!task)return ENOMEM;
	if(task_start(task)){
		task_free(task);
		return EIO;
	}
	task_get(task);
	task->itimer.fn=fire;
	uintn_t flags=spinlock_lock_irqsave(&task->itimer_lock);
	task->itimer_interval=1;
	task->itimer_armed=true;
	ktimer_arm(&task->itimer,timer_read_milliseconds()+1);
	spinlock_unlock_irqrestore(&task->itimer_lock,flags);
	if(task_join(task,NULL)){task_put(task);return EIO;}
	task_put(task);
	return 0;
}

REGISTER_SELFTEST(itimer_race,"itimer-race","sched_selftest",
	"ITIMER_REAL task release race self test",run,SELFTEST_DEFAULT);
