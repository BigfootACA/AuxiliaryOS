/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The task reaper runs for the tasks it frees and for nothing else: a zombie
 * its owner is to join (or its parent to wait for) leaves it asleep however
 * often the scheduler runs, while every task that becomes the reaper's is
 * still freed: a detached task that ends, one detached after it ended, a
 * zombie orphaned with no heir, and a zombie member of a PID namespace whose
 * PID 1 ends.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/pid.h>
#include<kernel/task/signal.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include "../../task/sched/sched-private.h"
#include<kernel/tests/selftest.h>

#undef TAG
#define TAG "reaper-test"

/* Scheduler passes the test makes while a joinable zombie stands. */
#define REAPER_TEST_PASSES 200U
/* Wakes and milliseconds the reaper may still spend in them, for tasks that end elsewhere. */
#define REAPER_TEST_SLACK 20U
/* How long a task that became the reaper's may stay listed, in 1 ms waits. */
#define REAPER_TEST_FREE_MS 2000U

extern list*sched_tasks;
extern size_t sched_zombie_count;

static int reaper_test_exit(void*arg){
	(void)arg;
	return 7;
}

static task*reaper_test_find(void){
	task*found=NULL;
	list*l;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->name&&!strcmp(t->name,"task-reaper")){
			found=t;
			break;
		}
	}while((l=list_next(l)));
	sched_lock_release();
	return found;
}

/*
 * Scheduler wakeup IPIs taken so far (the "scheduler-wakeup" interrupt), or
 * false where there is none (one CPU, or no IPI controller).
 */
static bool reaper_test_wakeup_ipis(uint64_t*count){
	unsigned cursor=0;
	irq_stat stat;
	while(irq_stat_next(&cursor,&stat))
		if(stat.name&&!strcmp(stat.name,"scheduler-wakeup")){
			*count=stat.count;
			return true;
		}
	return false;
}

static bool reaper_test_ended(task*t){
	bool ended;
	sched_lock_acquire();
	ended=t->state==TASK_ZOMBIE&&!t->oncpu;
	sched_lock_release();
	return ended;
}

static bool reaper_test_listed(pid_t pid){
	task*t=task_find_get(pid);
	if(!t)return false;
	task_put(t);
	return true;
}

/*
 * Starts a task that ends at once; returns it, or NULL, and its number in
 * *pid, read before it starts: a detached task may be freed as soon as it
 * has run, so the returned pointer is for a joinable one only.
 */
static task*reaper_test_start(const char*name,bool detached,pid_t*pid){
	task*t=task_create_kernel_ex(name,reaper_test_exit,NULL,TASK_PRIORITY_DEFAULT,detached);
	if(!t)return NULL;
	*pid=t->pid;
	if(task_start(t)){
		task_free(t);
		return NULL;
	}
	return t;
}

/*
 * A zombie fixture, as one that ended and whose parent does not wait for it:
 * never run (off every CPU), with ppid as its parent, and in proxy's PID
 * namespace (numbered after ns_parent there) when proxy is given. Linked
 * where the scheduler keeps its tasks; it becomes the reaper's only when
 * something detaches it. Returns its number, or 0.
 */
static pid_t reaper_test_zombie(pid_t ppid,nsproxy*proxy,task*ns_parent){
	task*z=task_new();
	pid_t pid;
	if(!z)return 0;
	if(!(z->signals=signal_state_new())){
		task_free(z);
		return 0;
	}
	if(proxy&&(task_nsproxy_install(z,nsproxy_get(proxy))||task_pid_ns_assign(z,ns_parent,0))){
		task_free(z);
		return 0;
	}
	pid=z->pid;
	z->ppid=ppid;
	z->state=TASK_ZOMBIE;
	sched_lock_acquire();
	list_obj_add(&sched_tasks,&z->all);
	sched_task_index_add_locked(z);
	__atomic_add_fetch(&sched_zombie_count,1,__ATOMIC_RELEASE);
	sched_lock_release();
	return pid;
}

/*
 * Whether the task numbered pid is freed within REAPER_TEST_FREE_MS. The
 * reaper is woken the moment a task becomes its to free; one it was not
 * woken for waits until an unrelated task wakes it (a minute here), so the
 * bound tells a missing wakeup from a slow one.
 */
static bool reaper_test_freed(pid_t pid){
	for(unsigned i=0;i<REAPER_TEST_FREE_MS&&reaper_test_listed(pid);i++)task_msleep(1);
	return !reaper_test_listed(pid);
}

/* Whether a PID 1 runs: an orphan would go to it rather than to the reaper. */
static bool reaper_test_init_runs(void){
	task*t=task_find_get(1);
	bool runs;
	if(!t)return false;
	sched_lock_acquire();
	runs=t->state!=TASK_ZOMBIE&&t->state!=TASK_DEAD;
	sched_lock_release();
	task_put(t);
	return runs;
}

/*
 * An orphan with no heir: a zombie whose parent ends while no PID 1 or
 * subreaper runs is detached by the parent's exit and must be freed.
 */
static unsigned reaper_test_orphan(void){
	task*parent;
	pid_t pid,zombie;
	int code=-1;
	if(reaper_test_init_runs()){
		log_error("FAIL: PID 1 runs, so an orphan goes to it: the orphan case cannot be checked");
		return 1;
	}
	if(!(parent=task_create_kernel_ex("reaper-test-orphan-parent",reaper_test_exit,NULL,
		TASK_PRIORITY_DEFAULT,false))){
		log_error("FAIL: cannot create the orphan's parent");
		return 1;
	}
	if(!(zombie=reaper_test_zombie(parent->tgid,NULL,NULL))){
		task_free(parent);
		log_error("FAIL: cannot create the orphan zombie");
		return 1;
	}
	pid=parent->pid;
	if(task_start(parent)){
		task_free(parent);
		log_error("FAIL: cannot start the orphan's parent (zombie %d left)",(int)zombie);
		return 1;
	}
	if(selftest_task_join(parent,&code)){
		log_error("FAIL: the orphan's parent %d does not end",(int)pid);
		return 1;
	}
	if(!reaper_test_freed(zombie)){
		log_error("FAIL: a zombie orphaned with no heir is not freed");
		return 1;
	}
	return 0;
}

/*
 * A PID namespace whose PID 1 ends: every member is detached, a member that
 * is already a zombie (its parent, kernel_main, never waits) among them, and
 * PID 1's exit waits until they are all gone.
 */
static unsigned reaper_test_namespace(void){
	nsproxy*base=task_nsproxy_get(task_current()),*proxy=NULL;
	pid_namespace*ns;
	task*init;
	pid_t zombie;
	int code=-1;
	bool first;
	if(!base||nsproxy_clone(base,CLONE_NEWPID,&proxy)||!proxy){
		nsproxy_put(base);
		log_error("FAIL: cannot create a PID namespace");
		return 1;
	}
	nsproxy_put(base);
	if(!(init=task_create_kernel_ex("reaper-test-ns-init",reaper_test_exit,NULL,
		TASK_PRIORITY_DEFAULT,false))){
		nsproxy_put(proxy);
		log_error("FAIL: cannot create the namespace's PID 1");
		return 1;
	}
	/* the install takes over proxy's reference; the member takes its own */
	if(task_nsproxy_install(init,proxy)||task_pid_ns_assign(init,task_current(),0)){
		task_free(init);
		log_error("FAIL: cannot put the PID 1 task in its namespace");
		return 1;
	}
	ns=pid_ns_active_get(init);
	first=ns&&ns->level>0&&task_tgid_nr(init,ns)==1;
	pid_ns_put(ns);
	if(!first){
		task_free(init);
		log_error("FAIL: the namespace's first task is not its PID 1");
		return 1;
	}
	if(!(zombie=reaper_test_zombie(2,init->nsproxy,init))){
		task_free(init);
		log_error("FAIL: cannot create the namespace's zombie member");
		return 1;
	}
	if(task_start(init)){
		task_free(init);
		log_error("FAIL: cannot start the namespace's PID 1 (zombie %d left)",(int)zombie);
		return 1;
	}
	/* PID 1's exit waits for its members to be gone: the member is looked for first */
	if(!reaper_test_freed(zombie)){
		log_error("FAIL: a zombie member of a PID namespace whose PID 1 ended is not freed");
		(void)selftest_task_join(init,&code);
		return 1;
	}
	if(selftest_task_join(init,&code)){
		log_error("FAIL: the namespace's PID 1 does not end once its zombie member is freed");
		return 1;
	}
	return 0;
}

static int reaper_test(void){
	task*reaper=reaper_test_find(),*zombie,*late;
	uint64_t switches,runtime,woken,spent,ipis=0,sent=0;
	bool counted;
	unsigned failures=0;
	pid_t pid;
	int code=0;
	if(!reaper){
		log_error("FAIL: no task-reaper task");
		return EIO;
	}
	if(!(zombie=reaper_test_start("reaper-test-joinable",false,&pid))){
		log_error("FAIL: cannot start the joinable task");
		return EIO;
	}
	selftest_wait_while(!reaper_test_ended(zombie))task_msleep(1);
	switches=__atomic_load_n(&reaper->switches,__ATOMIC_RELAXED);
	runtime=__atomic_load_n(&reaper->runtime_ms,__ATOMIC_RELAXED);
	counted=reaper_test_wakeup_ipis(&ipis);
	for(unsigned i=0;i<REAPER_TEST_PASSES;i++)task_msleep(1);
	woken=__atomic_load_n(&reaper->switches,__ATOMIC_RELAXED)-switches;
	spent=__atomic_load_n(&reaper->runtime_ms,__ATOMIC_RELAXED)-runtime;
	if(counted&&reaper_test_wakeup_ipis(&sent))sent-=ipis;
	if(woken>REAPER_TEST_SLACK||spent>REAPER_TEST_SLACK){
		failures++;
		log_error(
			"FAIL: the reaper ran %"FMT_U64" times (%"FMT_U64" ms) in %u passes beside a joinable zombie",
			woken,spent,REAPER_TEST_PASSES
		);
	}
	/* each pass may wake a CPU for the test's own timer: a reaper woken on every schedule sends far more */
	if(counted&&sent>2U*REAPER_TEST_PASSES+REAPER_TEST_SLACK){
		failures++;
		log_error(
			"FAIL: %"FMT_U64" scheduler wakeup IPIs in %u passes beside a joinable zombie",
			sent,REAPER_TEST_PASSES
		);
	}
	if(selftest_task_join(zombie,&code)||code!=7){
		failures++;
		log_error("FAIL: the joinable task joins with %d",code);
	}

	/* a detached task may be freed as soon as it has run: only its number, read before it started, is used */
	if(!reaper_test_start("reaper-test-detached",true,&pid)){
		failures++;
		log_error("FAIL: cannot start the detached task");
	}else if(!reaper_test_freed(pid)){
		failures++;
		log_error("FAIL: a detached task that ended is not freed");
	}

	if(!(late=reaper_test_start("reaper-test-detach-after",false,&pid))){
		failures++;
		log_error("FAIL: cannot start the task to detach after it ends");
	}else{
		selftest_wait_while(!reaper_test_ended(late))task_msleep(1);
		if(task_detach(late)){
			failures++;
			log_error("FAIL: cannot detach a task that ended");
		}else if(!reaper_test_freed(pid)){
			failures++;
			log_error("FAIL: a task detached after it ended is not freed");
		}
	}
	failures+=reaper_test_orphan();
	failures+=reaper_test_namespace();
	log_info("task reaper: %u failures",failures);
	return failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(reaper,"task-reaper",
	"the task reaper runs only for the tasks it frees, and frees each of them",reaper_test,SELFTEST_DEFAULT);
