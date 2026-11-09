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
	task_msleep(120);
	return 0;
}

static int run(void){
	task*task=task_create_kernel_ex("itimer-race",worker,NULL,
		TASK_PRIORITY_DEFAULT,false);
	if(!task)return ENOMEM;
	if(task_start(task)){
		task_free(task);
		return EIO;
	}
	task_msleep(1);
	ktimer_cancel(&task->itimer);
	task->itimer.fn=NULL;
	task->itimer_interval=0;
	task->itimer_armed=false;
	ktimer_cancel(&task->itimer);
	if(task_join(task,NULL))return EIO;
	return 0;
}

REGISTER_SELFTEST(itimer_race,"itimer-race","sched_selftest",
	"ITIMER_REAL task release race self test",run,SELFTEST_DEFAULT);
