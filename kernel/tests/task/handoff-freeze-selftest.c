/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Every task there is by the time the self tests run frozen for a handoff,
 * as kexec and leaving for firmware do, then let go again: none of them
 * may wait anywhere a freeze cannot reach. One that does is named, with
 * why, and the freeze tried again without it until it holds, so that each
 * one there is shows up in one run.
 */
#define TAG "handoff-freeze-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>

static int handoff_freeze_selftest(void){
	sched_handoff*handoff=sched_handoff_prepare();
	sched_handoff_info info={0};
	int r;
	if(!handoff){
		log_error("FAIL: a handoff to freeze for");
		return ENOMEM;
	}
	if((r=sched_handoff_begin(handoff,selftest_wait_budget()))){
		log_error("FAIL: the handoff begins: %s",strerror(r));
		(void)sched_handoff_destroy(handoff);
		return r;
	}
	r=sched_handoff_freeze(handoff,selftest_wait_budget());
	if(r&&!sched_handoff_query(handoff,&info)){
		task*blocking=task_find_get(info.blocking_task);
		log_error("FAIL: freeze blocked by task %d (%s), reason %d, %zu of %zu frozen",
			(int)info.blocking_task,blocking&&blocking->name?blocking->name:"?",
			(int)info.blocking_reason,info.frozen,info.participants);
		if(blocking)task_put(blocking);
	}else if(!r&&!sched_handoff_query(handoff,&info))
		log_info("handoff freeze self test done: %zu tasks frozen",info.frozen);
	(void)sched_handoff_cancel(handoff);
	(void)sched_handoff_destroy(handoff);
	return r?EIO:0;
}

REGISTER_DRIVER_SELFTEST(handoff_freeze,"handoff-freeze","every task frozen for a handoff",handoff_freeze_selftest,0);
