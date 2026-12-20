/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A process-directed signal must reach a live thread that does not block it.
 * The leader here blocks SIGTERM while its worker leaves it unblocked, so a
 * signal posted through the leader may only become pending on the worker.
 */
#define TAG "signal-thread-choice"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/signal.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<platform.h>
#include"../../../task/signal/signal-group.h"

typedef struct signal_thread_gate{
	volatile unsigned release;
}signal_thread_gate;

typedef struct signal_thread_cont{
	completion leader_ready;
	completion sibling_ready;
	completion proceed;
	completion done;
	volatile unsigned resumed;
	volatile unsigned stop_sibling;
}signal_thread_cont;

static int signal_thread_gated(void*context){
	signal_thread_gate*gate=context;
	while(!__atomic_load_n(&gate->release,__ATOMIC_ACQUIRE))task_msleep(1);
	return 0;
}

static bool signal_thread_pending(task*t,int sig){
	uintn_t flags;
	bool pending;
	flags=spinlock_lock_irqsave(&t->signals->lock);
	pending=(t->signals->pending&sigmask(sig))!=0;
	spinlock_unlock_irqrestore(&t->signals->lock,flags);
	return pending;
}

static bool signal_thread_group_pending(task*t,int sig){
	return signal_group_pending_mask(t->group,sigmask(sig),0)!=0;
}

static bool signal_thread_stopped(task*t){
	bool stopped;
	sched_lock_acquire();
	stopped=t->state==TASK_STOPPED;
	sched_lock_release();
	return stopped;
}

static void signal_thread_block_cont(task*t){
	t->signals->blocked|=sigmask(SIGCONT);
}

static void signal_thread_add_pending(task*t,int sig){
	uintn_t flags;
	flags=spinlock_lock_irqsave(&t->signals->lock);
	t->signals->pending|=sigmask(sig);
	spinlock_unlock_irqrestore(&t->signals->lock,flags);
}

static int signal_thread_choice_selftest(void){
	signal_thread_gate gate={0};
	task*leader=NULL,*exiting=NULL,*worker=NULL;
	bool leader_started=false,exiting_started=false,worker_started=false;
	bool leader_pending,exiting_pending,worker_pending,group_pending;
	int result=0,code,r;
	leader=task_create_kernel_ex("signal-thread-leader",signal_thread_gated,
		&gate,TASK_PRIORITY_DEFAULT,false);
	exiting=task_create_kernel_ex("signal-thread-exiting",signal_thread_gated,
		&gate,TASK_PRIORITY_DEFAULT,false);
	worker=task_create_kernel_ex("signal-thread-worker",signal_thread_gated,
		&gate,TASK_PRIORITY_DEFAULT,false);
	if(!leader||!exiting||!worker){
		result=ENOMEM;
		goto out;
	}
	leader->signals=signal_state_new();
	exiting->signals=signal_state_new();
	worker->signals=signal_state_new();
	if(!leader->signals||!exiting->signals||!worker->signals){
		result=ENOMEM;
		goto out;
	}
	exiting->tgid=leader->tgid;
	worker->tgid=leader->tgid;
	if(task_group_join(exiting,leader->group)||
		task_group_join(worker,leader->group)){
		result=EIO;
		goto out;
	}
	leader->signals->blocked=sigmask(SIGTERM);
	exiting->exiting=true;
	if(task_start(leader)){
		result=EIO;
		goto out;
	}
	leader_started=true;
	if(task_start(exiting)){
		result=EIO;
		goto out;
	}
	exiting_started=true;
	if(task_start(worker)){
		result=EIO;
		goto out;
	}
	worker_started=true;
	if((r=signal_send_process(leader,SIGTERM,SI_USER,0))!=0){
		log_error("signal_send_process returned %d",r);
		result=EIO;
	}
	leader_pending=signal_thread_pending(leader,SIGTERM);
	exiting_pending=signal_thread_pending(exiting,SIGTERM);
	worker_pending=signal_thread_pending(worker,SIGTERM);
	group_pending=signal_thread_group_pending(leader,SIGTERM);
	if(leader_pending||exiting_pending||worker_pending||!group_pending){
		log_error("leader_pending=%u exiting_pending=%u worker_pending=%u group_pending=%u",
			leader_pending,exiting_pending,worker_pending,group_pending);
		result=EIO;
	}
out:
	__atomic_store_n(&gate.release,1,__ATOMIC_RELEASE);
	if(worker_started&&(selftest_task_join(worker,&code)||code))result=EIO;
	if(exiting_started&&(selftest_task_join(exiting,&code)||code))result=EIO;
	if(leader_started&&(selftest_task_join(leader,&code)||code))result=EIO;
	if(worker&&!worker_started)task_free(worker);
	if(exiting&&!exiting_started)task_free(exiting);
	if(leader&&!leader_started)task_free(leader);
	return result;
}

static int signal_cont_leader(void*context){
	signal_thread_cont*state=context;
	complete(&state->leader_ready);
	if(wait_for_completion(&state->proceed))return EIO;
	task_stop_current(SIGSTOP);
	__atomic_store_n(&state->resumed,1,__ATOMIC_RELEASE);
	complete(&state->done);
	return 0;
}

static int signal_cont_sibling(void*context){
	signal_thread_cont*state=context;
	complete(&state->sibling_ready);
	while(!__atomic_load_n(&state->stop_sibling,__ATOMIC_ACQUIRE))task_msleep(1);
	return 0;
}

static int signal_thread_cont_selftest(void){
	signal_thread_cont state={0};
	task*leader=NULL,*sibling=NULL;
	bool leader_started=false,sibling_started=false;
	bool stopped=false;
	int result=0,code,r;
	completion_init(&state.leader_ready,"signal-cont-leader");
	completion_init(&state.sibling_ready,"signal-cont-sibling");
	completion_init(&state.proceed,"signal-cont-proceed");
	completion_init(&state.done,"signal-cont-done");
	leader=task_create_kernel_ex("signal-cont-leader",signal_cont_leader,&state,
		TASK_PRIORITY_DEFAULT,false);
	sibling=task_create_kernel_ex("signal-cont-sibling",signal_cont_sibling,&state,
		TASK_PRIORITY_DEFAULT,false);
	if(!leader||!sibling){
		result=ENOMEM;
		goto out;
	}
	leader->signals=signal_state_new();
	sibling->signals=signal_state_new();
	if(!leader->signals||!sibling->signals){
		result=ENOMEM;
		goto out;
	}
	sibling->tgid=leader->tgid;
	if(task_group_join(sibling,leader->group)){
		result=EIO;
		goto out;
	}
	signal_thread_block_cont(leader);
	if(task_start(leader)){
		result=EIO;
		goto out;
	}
	leader_started=true;
	if(task_start(sibling)){
		result=EIO;
		goto out;
	}
	sibling_started=true;
	if(selftest_wait_completion(&state.leader_ready)||
		selftest_wait_completion(&state.sibling_ready)){
		log_error("SIGCONT fixtures did not start");
		result=EIO;
		goto out;
	}
	complete(&state.proceed);
	for(unsigned i=0;i<5000&&!stopped;i++){
		stopped=signal_thread_stopped(leader);
		if(!stopped)task_msleep(1);
	}
	if(!stopped){
		log_error("leader did not stop");
		result=EIO;
		goto out;
	}
	signal_thread_add_pending(leader,SIGSTOP);
	if((r=signal_send_process(leader,SIGCONT,SI_USER,0))!=0){
		log_error("SIGCONT returned %d",r);
		result=EIO;
		goto out;
	}
	if(selftest_wait_completion(&state.done)||
		!__atomic_load_n(&state.resumed,__ATOMIC_ACQUIRE)){
		log_error("stopped leader did not resume");
		result=EIO;
	}else if(signal_thread_pending(leader,SIGSTOP)){
		log_error("SIGCONT left a stop pending on the leader");
		result=EIO;
	}
out:
	__atomic_store_n(&state.stop_sibling,1,__ATOMIC_RELEASE);
	complete(&state.proceed);
	if(leader_started)task_continue(leader);
	if(sibling_started&&(selftest_task_join(sibling,&code)||code))result=EIO;
	if(leader_started&&(selftest_task_join(leader,&code)||code))result=EIO;
	if(sibling&&!sibling_started)task_free(sibling);
	if(leader&&!leader_started)task_free(leader);
	return result;
}

typedef struct signal_shared_gate{
	volatile unsigned release;
}signal_shared_gate;

static int signal_shared_task(void*context){
	signal_shared_gate*gate=context;
	while(!__atomic_load_n(&gate->release,__ATOMIC_ACQUIRE))task_msleep(1);
	return 0;
}

static void signal_thread_set_blocked(task*t,int sig,bool blocked){
	uintn_t flags;
	flags=spinlock_lock_irqsave(&t->signals->lock);
	if(blocked)t->signals->blocked|=sigmask(sig);
	else t->signals->blocked&=~sigmask(sig);
	spinlock_unlock_irqrestore(&t->signals->lock,flags);
}

static int signal_shared_exit_selftest(void){
	signal_shared_gate leader_gate={0},worker_gate={0};
	struct k_siginfo info;
	task*leader=NULL,*worker=NULL;
	bool leader_started=false,worker_started=false;
	int result=0,code,sig;
	leader=task_create_kernel_ex("signal-shared-leader",signal_shared_task,
		&leader_gate,TASK_PRIORITY_DEFAULT,false);
	worker=task_create_kernel_ex("signal-shared-worker",signal_shared_task,
		&worker_gate,TASK_PRIORITY_DEFAULT,false);
	if(!leader||!worker){
		result=ENOMEM;
		goto out;
	}
	leader->signals=signal_state_new();
	worker->signals=signal_state_new();
	if(!leader->signals||!worker->signals){
		result=ENOMEM;
		goto out;
	}
	worker->tgid=leader->tgid;
	if(task_group_join(worker,leader->group)){
		result=EIO;
		goto out;
	}
	signal_thread_set_blocked(leader,SIGTERM,true);
	signal_thread_set_blocked(worker,SIGTERM,true);
	if(task_start(leader)){
		result=EIO;
		goto out;
	}
	leader_started=true;
	if(task_start(worker)){
		result=EIO;
		goto out;
	}
	worker_started=true;
	if(signal_send_process(leader,SIGTERM,SI_USER,0)){
		result=EIO;
		goto out;
	}
	__atomic_store_n(&leader_gate.release,1,__ATOMIC_RELEASE);
	if(selftest_task_join(leader,&code)){
		result=EIO;
		goto out;
	}
	leader_started=false;
	leader=NULL;
	if(code){
		result=EIO;
		goto out;
	}
	if(!signal_thread_group_pending(worker,SIGTERM)){
		log_error("shared pending was lost with the fallback thread");
		result=EIO;
		goto out;
	}
	signal_thread_set_blocked(worker,SIGTERM,false);
	if(!signal_pending(worker)){
		log_error("the remaining thread cannot see the shared pending signal");
		result=EIO;
		goto out;
	}
	sig=signal_group_take(worker->group,~0ULL,0,&info);
	if(sig!=SIGTERM){
		log_error("the remaining thread took signal %d",sig);
		result=EIO;
	}
out:
	__atomic_store_n(&leader_gate.release,1,__ATOMIC_RELEASE);
	__atomic_store_n(&worker_gate.release,1,__ATOMIC_RELEASE);
	if(worker_started&&(selftest_task_join(worker,&code)||code))result=EIO;
	if(leader_started&&(selftest_task_join(leader,&code)||code))result=EIO;
	if(worker&&!worker_started)task_free(worker);
	if(leader&&!leader_started)task_free(leader);
	return result;
}

REGISTER_DRIVER_SELFTEST(signal_thread_choice,"signal-thread-choice",
	"process signal selects an unblocked thread",signal_thread_choice_selftest,
	SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(signal_thread_cont,"signal-thread-cont",
	"process SIGCONT resumes the stopped suggested thread",
	signal_thread_cont_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(signal_shared_exit,"signal-shared-exit",
	"group pending survives the selected thread exiting",
	signal_shared_exit_selftest,SELFTEST_DEFAULT);
