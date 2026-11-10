/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handoff-test-private.h"

typedef enum stopped_wakeup{
	STOPPED_NO_WAKEUP,
	STOPPED_CONTINUE,
	STOPPED_KILL,
}stopped_wakeup;

static bool stopped_off_cpu(task*thread){
	selftest_wait wait=selftest_wait_begin("job-control task stops off CPU",__FILE__,__LINE__);
	for(;;){
		sched_lock_acquire();
		bool stopped=thread->state==TASK_STOPPED&&!thread->oncpu;
		unsigned state=thread->state;
		bool oncpu=thread->oncpu;
		sched_lock_release();
		if(stopped)return true;
		selftest_wait_check(&wait,true,"state=%u oncpu=%u",state,(unsigned)oncpu);
		task_msleep(1);
	}
}

static bool frozen_state(task*thread,task_state state){
	sched_lock_acquire();
	bool frozen=thread->handoff_frozen&&thread->state==state&&!thread->oncpu&&thread->queue_kind==TASK_QUEUE_NONE;
	sched_lock_release();
	return frozen;
}

static void stopped_case(stopped_wakeup wakeup){
	handoff_user user={0};
	sched_handoff*token=NULL;
	if(!handoff_check(handoff_user_start(&user),"start a real EL0 task for stopped-task handoff"))return;
	uint32_t*counter=mm_pinned_data(user.memory)+PAGE_SIZE+sizeof(uint32_t);
	if(!handoff_check(handoff_wait_counter(counter,0),"the job-control test task runs before SIGSTOP"))goto done;
	if(!handoff_check(!signal_send(user.thread,SIGSTOP,SI_KERNEL,0)&&stopped_off_cpu(user.thread),"SIGSTOP retires the EL0 task from its CPU"))goto done;
	token=sched_handoff_prepare();
	if(!handoff_check(token!=NULL,"prepare a handoff with an already stopped task"))goto done;
	if(!handoff_check(!sched_handoff_begin(token,selftest_wait_budget())&&!sched_handoff_freeze(token,selftest_wait_budget()),"job-control stops do not block machine freezing"))goto done;
	handoff_check(frozen_state(user.thread,TASK_STOPPED),"freezing preserves the stopped task without queueing it");
	uint32_t previous=handoff_user_count(&user);
	if(wakeup!=STOPPED_NO_WAKEUP){
		int signal=wakeup==STOPPED_CONTINUE?SIGCONT:SIGKILL;
		handoff_check(!signal_send(user.thread,signal,SI_KERNEL,0),"record the stopped task's wake signal during freeze");
		handoff_check(frozen_state(user.thread,TASK_READY),"a wake records readiness without releasing the machine freeze");
	}
	task_msleep(20);
	handoff_check(handoff_user_count(&user)==previous,"the stopped EL0 loop never executes during freeze");
	sched_handoff_info info={0};
	handoff_check(
		!sched_handoff_query(token,&info)&&info.state==SCHED_HANDOFF_FROZEN&&info.frozen==info.participants,
		"stopped and pending-wakeup contexts remain acknowledged participants"
	);
	handoff_check(!sched_handoff_cancel(token),"cancel the stopped-task machine freeze");
	if(wakeup==STOPPED_NO_WAKEUP){
		task_msleep(20);
		handoff_check(stopped_off_cpu(user.thread)&&handoff_user_count(&user)==previous,"rollback alone cannot continue a job-control stop");
		handoff_check(!signal_send(user.thread,SIGCONT,SI_KERNEL,0),"explicit SIGCONT releases the preserved stop after rollback");
	}
	if(wakeup==STOPPED_KILL){
		int code=0;
		handoff_check(!task_join(user.thread,&code)&&code==128+SIGKILL,"rollback delivers the pending SIGKILL through the saved signal frame");
		user.started=false;
		user.thread=NULL;
	}else handoff_check(handoff_wait_counter(counter,previous),"SIGCONT resumes the actual EL0 loop after rollback");
done:
	if(token){
		(void)sched_handoff_cancel(token);
		handoff_check(!sched_handoff_destroy(token),"release the stopped-task handoff token");
	}
	if(user.started)(void)signal_send(user.thread,SIGCONT,SI_KERNEL,0);
	handoff_user_stop(&user);
}

void handoff_stopped_test(void){
	stopped_case(STOPPED_NO_WAKEUP);
	stopped_case(STOPPED_CONTINUE);
	stopped_case(STOPPED_KILL);
}
