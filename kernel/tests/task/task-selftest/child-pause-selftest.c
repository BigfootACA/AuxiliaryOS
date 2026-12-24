/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A child stops, continues or ends while its change before that is yet to be
 * told: whoever is late with the older one leaves the SIGCHLD of the parent
 * saying what the child did last.
 */
#define TAG "child-pause"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include"../../../task/sched/pause-test.h"

// what is told late, and what overtakes it
enum{STOP_CONTINUE,CONTINUE_STOP,CONTINUE_END,CONTINUE_HANDED,CASES};

#define PAUSE_WAIT_MS 5000

typedef struct pause_state{
	// the child is handed to heir in the last case
	task*parent,*heir,*child;
	volatile unsigned end;
	volatile unsigned looked;
	unsigned which;
	unsigned hooked;
	int code;
}pause_state;

// a hook may still be looked at by another task while it is cleared
static pause_state paused;

static int pause_told(pause_state*s){
	signal_state*signals=(s->which==CONTINUE_HANDED?s->heir:s->parent)->signals;
	uintn_t flags=spinlock_lock_irqsave(&signals->lock);
	int code=signals->info[SIGCHLD-1].si_code;
	spinlock_unlock_irqrestore(&signals->lock,flags);
	return code;
}

// until the child is off its stack in that state, with all it does then done
static bool pause_wait(pause_state*s,task_state state){
	for(unsigned i=0;i<PAUSE_WAIT_MS;i++){
		sched_lock_acquire();
		bool there=s->child->state==state&&!s->child->oncpu;
		sched_lock_release();
		if(there)return true;
		task_msleep(1);
	}
	return false;
}

static void pause_hook(task*child,int code,void*context){
	pause_state*s=context;
	if(child!=s->child||code!=(s->which==STOP_CONTINUE?CLD_STOPPED:CLD_CONTINUED)||s->hooked)return;
	s->hooked++;
	switch(s->which){
		case STOP_CONTINUE:task_continue(child);break;
		case CONTINUE_STOP:(void)pause_wait(s,TASK_STOPPED);break;
		case CONTINUE_HANDED:
			sched_lock_acquire();
			child->ppid=s->heir->pid;
			sched_lock_release();
			break;
		default:(void)pause_wait(s,TASK_ZOMBIE);break;
	}
}

static int pause_parent(void*argument){
	pause_state*s=argument;
	while(!__atomic_load_n(&s->end,__ATOMIC_ACQUIRE))task_msleep(1);
	return 0;
}

static int pause_child(void*argument){
	pause_state*s=argument;
	task_stop_current(SIGSTOP);
	if(s->which==STOP_CONTINUE)s->code=pause_told(s);
	if(s->which==CONTINUE_STOP)task_stop_current(SIGSTOP);
	// its end is told to the heir as well
	while(s->which==CONTINUE_HANDED&&!__atomic_load_n(&s->looked,__ATOMIC_ACQUIRE))task_msleep(1);
	return 0;
}

static int pause_case(unsigned which){
	static const int last[CASES]={CLD_CONTINUED,CLD_STOPPED,CLD_EXITED,CLD_CONTINUED};
	pause_state*s=&paused;
	bool parent=false,heir=false,child=false;
	int result=ENOMEM;
	memzero(s,sizeof(*s));
	s->which=which;
	s->parent=task_create_kernel_ex("child-pause-to",pause_parent,s,TASK_PRIORITY_DEFAULT,false);
	s->heir=task_create_kernel_ex("child-pause-heir",pause_parent,s,TASK_PRIORITY_DEFAULT,false);
	s->child=task_create_kernel_ex("child-pause",pause_child,s,TASK_PRIORITY_DEFAULT,false);
	if(!s->parent||!s->heir||!s->child)goto out;
	if(!(s->parent->signals=signal_state_new())||!(s->heir->signals=signal_state_new())||
		!(s->child->signals=signal_state_new()))goto out;
	// kept pending, as the default action would drop it
	s->parent->signals->blocked=s->heir->signals->blocked=sigmask(SIGCHLD);
	sched_lock_acquire();
	s->child->ppid=s->parent->pid;
	sched_lock_release();
	task_get(s->parent);
	task_get(s->heir);
	task_get(s->child);
	if((result=task_start(s->parent)))goto put;
	parent=true;
	if((result=task_start(s->heir)))goto put;
	heir=true;
	if(which==STOP_CONTINUE)pause_test_set_hook(pause_hook,s);
	if((result=task_start(s->child)))goto put;
	child=true;
	result=EIO;
	if(which!=STOP_CONTINUE){
		if(!pause_wait(s,TASK_STOPPED))goto put;
		pause_test_set_hook(pause_hook,s);
		task_continue(s->child);
		s->code=pause_told(s);
		pause_test_set_hook(NULL,NULL);
		__atomic_store_n(&s->looked,1,__ATOMIC_RELEASE);
		if(which==CONTINUE_STOP)task_continue(s->child);
	}
	if(!pause_wait(s,TASK_ZOMBIE))goto put;
	if(s->hooked&&s->code==last[which])result=0;
	else log_error("FAIL: which=%u hooked=%u code=%d",which,s->hooked,s->code);
put:
	pause_test_set_hook(NULL,NULL);
	__atomic_store_n(&s->end,1,__ATOMIC_RELEASE);
	__atomic_store_n(&s->looked,1,__ATOMIC_RELEASE);
	if(child&&result)task_continue(s->child);
	if(child)selftest_task_join(s->child,NULL);
	if(heir)selftest_task_join(s->heir,NULL);
	if(parent)selftest_task_join(s->parent,NULL);
	task_put(s->child);
	task_put(s->heir);
	task_put(s->parent);
out:
	if(!child&&s->child)task_free(s->child);
	if(!heir&&s->heir)task_free(s->heir);
	if(!parent&&s->parent)task_free(s->parent);
	return result;
}

static int child_pause_selftest(void){
	int result=0,r;
	if(!sched_is_enabled())return ENOTSUP;
	for(unsigned which=0;which<CASES;which++)if((r=pause_case(which)))result=r;
	return result;
}

REGISTER_DRIVER_SELFTEST(child_pause,"child-pause",
	"a parent is told last what its child did last",
	child_pause_selftest,SELFTEST_DEFAULT);
