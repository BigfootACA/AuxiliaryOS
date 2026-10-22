/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Stopping a kernel task, as Linux's kthread_stop does, see
 * <kernel/task/wait-event.h>
 */
#define TAG "kthread"
#include<defines.h>
#include<errno.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/wait-event.h>

bool kthread_should_stop(void){
	task*t=task_current();
	return t&&__atomic_load_n(&t->kthread_stopping,__ATOMIC_ACQUIRE);
}

int kthread_stop(task*t){
	int code=0,r;
	if(unlikely(!t))return -EINVAL;
	__atomic_store_n(&t->kthread_stopping,true,__ATOMIC_RELEASE);
	// out of whatever wait it is in, to look at kthread_should_stop()
	(void)task_wake(t);
	if((r=task_join(t,&code)))return -r;
	return code;
}
