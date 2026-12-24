/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A parent changes what it does with SIGCHLD just as a child of its own, or
 * one that ended already and is handed to it, has asked: the child goes by
 * the action there is when it is settled, not by the one it was told of. A
 * parent that never stops changing it does not keep the child from ending,
 * and one that ends itself leaves the child to the next in line.
 */
#define TAG "child-autoreap"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"../../../task/sched/autoreap-test.h"

enum{GRAND,PARENT,MIDDLE,CHILD,TASKS};

// what the parent does once it was asked: set its action, exec and set it, set it each time, or end
enum{CHANGE_SET,CHANGE_EXEC,CHANGE_ALWAYS,CHANGE_END,CHANGES};

// how often it is changed at most, and by how many it is to be settled
#define ALWAYS_LIMIT 1000
#define ALWAYS_SETTLED 100

typedef struct autoreap_state{
	task*tasks[TASKS];
	volatile unsigned go[TASKS];
	bool ignore;
	unsigned change;
	bool single;
	volatile unsigned changed;
}autoreap_state;

typedef struct autoreap_entry{
	autoreap_state*state;
	unsigned index;
}autoreap_entry;

// a hook may still be looked at by another task that ends while it is cleared
static autoreap_state autoreap;

static int autoreap_task(void*argument){
	autoreap_entry*e=argument;
	while(!__atomic_load_n(&e->state->go[e->index],__ATOMIC_ACQUIRE))task_msleep(1);
	return 0;
}

static void autoreap_set(task*t,bool ignore){
	signal_handlers*h=signal_state_handlers_get(t->signals);
	struct k_sigaction action={.handler=ignore?SIG_IGN:SIG_DFL};
	if(!h)return;
	spinlock_lock(&h->lock);
	signal_action_set_locked(h,SIGCHLD,&action);
	spinlock_unlock(&h->lock);
	signal_state_handlers_put(h);
}

static bool autoreap_ended(task*t){
	bool ended;
	sched_lock_acquire();
	ended=(t->state==TASK_ZOMBIE||t->state==TASK_DEAD)&&!t->oncpu;
	sched_lock_release();
	return ended;
}

// lets one of them end, and waits until it is off its stack with all it does then done
static void autoreap_end(autoreap_state*s,unsigned index){
	__atomic_store_n(&s->go[index],1,__ATOMIC_RELEASE);
	do task_msleep(1);while(!autoreap_ended(s->tasks[index]));
}

static void autoreap_hook(task*self,pid_t parent,void*context){
	autoreap_state*s=context;
	task*to=s->tasks[PARENT];
	signal_handlers*prepared;
	bool due;
	if(self!=s->tasks[MIDDLE]&&self!=s->tasks[CHILD])return;
	sched_lock_acquire();
	due=parent==to->pid&&s->changed<(s->change==CHANGE_ALWAYS?ALWAYS_LIMIT:1);
	// with one CPU the parent can only end before the one that asked is a zombie, which must not sleep
	if(s->tasks[CHILD]->ppid!=parent&&!(s->change==CHANGE_END&&s->single))due=false;
	if(due)s->changed++;
	sched_lock_release();
	if(!due)return;
	if(s->change==CHANGE_END){
		uint64_t end=timer_read_milliseconds()+5000;
		if(self->state!=TASK_ZOMBIE){
			autoreap_end(s,PARENT);
			return;
		}
		__atomic_store_n(&s->go[PARENT],1,__ATOMIC_RELEASE);
		while(!autoreap_ended(to)&&timer_read_milliseconds()<end)cpu_relax();
		return;
	}
	// as an exec of the parent does, which has a table of its own from then on
	if(s->change==CHANGE_EXEC&&!signal_state_handlers_prepare(to->signals,&prepared))
		signal_state_handlers_install(to->signals,prepared);
	autoreap_set(to,s->change==CHANGE_ALWAYS?(s->changed&1)==s->ignore:s->ignore);
}

static bool autoreap_single(void){
	unsigned running=0;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)running++;
	return running<2;
}

static int autoreap_case(bool orphan,bool ignore,unsigned change){
	autoreap_state*s=&autoreap;
	bool settled,own;
	autoreap_entry entries[TASKS];
	unsigned started=0;
	bool kept[TASKS]={false},reaped;
	int result=ENOMEM;
	memzero(s,sizeof(*s));
	s->ignore=ignore;
	s->change=change;
	s->single=autoreap_single();
	for(unsigned i=0;i<TASKS;i++){
		entries[i]=(autoreap_entry){s,i};
		task*t=task_create_kernel_ex("child-autoreap",autoreap_task,&entries[i],TASK_PRIORITY_DEFAULT,false);
		if(!(s->tasks[i]=t)||!(t->signals=signal_state_new()))goto out;
	}
	autoreap_set(s->tasks[GRAND],ignore);
	autoreap_set(s->tasks[PARENT],!ignore);
	sched_lock_acquire();
	s->tasks[GRAND]->child_subreaper=true;
	s->tasks[PARENT]->child_subreaper=true;
	s->tasks[PARENT]->ppid=s->tasks[GRAND]->pid;
	s->tasks[MIDDLE]->ppid=s->tasks[PARENT]->pid;
	s->tasks[CHILD]->ppid=s->tasks[orphan?MIDDLE:PARENT]->pid;
	sched_lock_release();
	for(;started<TASKS;started++){
		task_get(s->tasks[started]);
		if((result=task_start(s->tasks[started]))){
			task_put(s->tasks[started]);
			goto out;
		}
	}
	autoreap_test_set_hook(autoreap_hook,s);
	autoreap_end(s,CHILD);
	if(orphan)autoreap_end(s,MIDDLE);
	autoreap_test_set_hook(NULL,NULL);
	sched_lock_acquire();
	reaped=s->tasks[CHILD]->detached;
	// left to nobody, or to the one that is its parent now
	own=s->tasks[CHILD]->ppid==(reaped?0:s->tasks[change==CHANGE_END?GRAND:PARENT]->pid);
	settled=own&&!s->tasks[CHILD]->handed_over;
	sched_lock_release();
	// either action was there while it ended, when it never stopped changing
	if(change==CHANGE_ALWAYS)settled=settled&&s->changed<ALWAYS_SETTLED;
	else settled=settled&&reaped==ignore;
	result=s->changed&&settled?0:EIO;
	if(result)log_error("FAIL: orphan=%u ignore=%u change=%u changed=%u reaped=%u own=%u",
		orphan,ignore,change,s->changed,reaped,own);
out:
	for(unsigned i=TASKS;i--;){
		task*t=s->tasks[i];
		if(i>=started){
			if(t)task_free(t);
			continue;
		}
		autoreap_end(s,i);
		sched_lock_acquire();
		kept[i]=!t->detached;
		sched_lock_release();
		if(kept[i])selftest_task_join(t,NULL);
		task_put(t);
	}
	return result;
}

static int child_autoreap_selftest(void){
	int result=0,r;
	if(!sched_is_enabled())return ENOTSUP;
	for(unsigned at=0;at<CHANGES*4;at++)if((r=autoreap_case(at&1,at&2,at>>2)))result=r;
	return result;
}

REGISTER_DRIVER_SELFTEST(child_autoreap,"child-autoreap",
	"a child that ends goes by the SIGCHLD action its parent has then",
	child_autoreap_selftest,SELFTEST_DEFAULT);
