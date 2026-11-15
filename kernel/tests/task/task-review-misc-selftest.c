/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Regressions for task, exec and time review findings.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/nodemask.h>
#include<kernel/mm/vma.h>
#include<kernel/task/cgroup.h>
#include<kernel/task/exec.h>
#include<kernel/task/fd.h>
#include<kernel/task/signal.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include "../../task/sched/sched-private.h"
#include<kernel/soc/cpu.h>
#include<kernel/tests/selftest.h>

#undef TAG
#define TAG "review-misc-test"

extern list*sched_tasks;
#ifdef CONFIG_SCHED_SELFTEST
extern void(*cgroup_cpuset_test_mm)(task*,mm_struct*);
extern spinlock cgroup_lock;
#endif

static task*cpuset_target;
static mm_struct*cpuset_pinned;
static bool cpuset_visited;

typedef struct setgroups_atomic_result{
	unsigned before,after;
	bool seen;
}setgroups_atomic_result;

static void setgroups_atomic_capture(void*opaque,unsigned before,unsigned after){
	setgroups_atomic_result*result=opaque;
	result->before=before;
	result->after=after;
	result->seen=true;
}

#define FUTEX_WAIT 0

typedef struct futex_timeout_state{
	mm_struct*mm;
	uintn_t address;
	uintn_t timeout;
	int result;
	bool prepared;
	uint64_t deadline;
}futex_timeout_state;

static int misc_result(const char*name,unsigned checks,unsigned failures){
	log_debug("%s: %u checks, %u failures",name,checks,failures);
	return failures?EIO:0;
}

static int misc_run_user_probe(const char*name,const char*mode);

static int misc_setgroups_atomic_test(void){
	setgroups_atomic_result observed={0};
	int result;
	syscall_setgroups_test_set_hook(setgroups_atomic_capture,&observed);
	result=misc_run_user_probe("review-misc-setgroups-atomic","--setgroups-atomic");
	syscall_setgroups_test_set_hook(NULL,NULL);
	if(result||!observed.seen||observed.before!=observed.after){
		log_error("FAIL: setgroups changed atomic depth (seen %u, %u -> %u, result %d)",
			observed.seen,observed.before,observed.after,result);
		return misc_result("setgroups atomic depth",1,1);
	}
	return misc_result("setgroups atomic depth",1,0);
}

REGISTER_DRIVER_SELFTEST(misc_setgroups_atomic,"review-misc-setgroups-atomic",
	"setgroups restores the caller atomic depth on SMP",misc_setgroups_atomic_test,
	SELFTEST_DEFAULT);

static int misc_run_user_probe(const char*name,const char*mode){
	char*argv[]={"/usr/bin/ktest",(char*)mode,NULL};
	char*envp[]={"PATH=/usr/bin",NULL};
	task*child;
	int code=-1,joined;
	if(!(child=user_task_create_args(name,argv[0],argv,envp)))return ENOMEM;
	if(task_start(child)){
		user_task_discard(child);
		return EIO;
	}
	joined=selftest_join_wait(child,&code,"user probe exits",__FILE__,__LINE__);
	if(joined||code){
		log_error("FAIL: %s exited with status %d error %d",name,code,joined);
		return EIO;
	}
	return 0;
}

#ifdef CONFIG_SCHED_SELFTEST
static void cpuset_capture_mm(task*t,mm_struct*mm){
	if(t!=cpuset_target)return;
	cpuset_visited=true;
	cpuset_pinned=mm;
}

static int cpuset_releasing_mm_test(void){
	task*t=NULL;
	mm_struct*mm=NULL,*held=NULL;
	unsigned failures=0;
	int r;
	if(!(t=task_new())||!(mm=mm_new())){
		failures++;
		log_error("FAIL: cannot create the cpuset refresh fixture");
		goto out;
	}
	if(!(held=mm_ref(mm))){
		failures++;
		log_error("FAIL: cannot retain the cpuset refresh address space");
		goto out;
	}
	t->state=TASK_SLEEP;
	t->mm=mm;
	t->mm_releasing=true;
	nodemask_zero(&t->mems_allowed);
	cpuset_target=t;
	cpuset_visited=false;
	cpuset_pinned=NULL;
	sched_lock_acquire();
	list_obj_add(&sched_tasks,&t->all);
	sched_task_index_add_locked(t);
	sched_lock_release();
	spinlock_lock(&cgroup_lock);
	cgroup_cpuset_test_mm=cpuset_capture_mm;
	spinlock_unlock(&cgroup_lock);
	r=cgroup_cpuset_refresh(&cgroup_root);
	spinlock_lock(&cgroup_lock);
	cgroup_cpuset_test_mm=NULL;
	spinlock_unlock(&cgroup_lock);
	if(r){
		failures++;
		log_error("FAIL: cpuset refresh failed: %d",r);
	}else if(!cpuset_visited){
		failures++;
		log_error("FAIL: cpuset refresh did not visit the test task");
	}else if(cpuset_pinned){
		failures++;
		log_error("FAIL: cpuset refresh pinned an address space being released");
	}
	t->mm_releasing=false;
	nodemask_zero(&t->mems_allowed);
	cpuset_visited=false;
	cpuset_pinned=NULL;
	spinlock_lock(&cgroup_lock);
	cgroup_cpuset_test_mm=cpuset_capture_mm;
	spinlock_unlock(&cgroup_lock);
	r=cgroup_cpuset_refresh(&cgroup_root);
	spinlock_lock(&cgroup_lock);
	cgroup_cpuset_test_mm=NULL;
	spinlock_unlock(&cgroup_lock);
	if(r){
		failures++;
		log_error("FAIL: cpuset live control refresh failed: %d",r);
	}else if(!cpuset_visited||cpuset_pinned!=mm){
		failures++;
		log_error("FAIL: cpuset live control did not pin the task address space");
	}
out:
	spinlock_lock(&cgroup_lock);
	cgroup_cpuset_test_mm=NULL;
	spinlock_unlock(&cgroup_lock);
	if(t){
		sched_lock_acquire();
		if(t->all.prev||t->all.next){
			sched_task_index_remove_locked(t);
			list_obj_strip(&sched_tasks,&t->all);
		}
		sched_lock_release();
		t->mm_releasing=false;
		task_free(t);
	}
	mm_unref(held);
	cpuset_target=NULL;
	cpuset_pinned=NULL;
	return misc_result("cpuset refresh mm lifetime",6,failures);
}
#endif

REGISTER_DRIVER_SELFTEST(misc_cpuset_mm,"review-misc-task-mm",
	"cgroup cpuset refresh pins only live task address spaces",
	cpuset_releasing_mm_test,SELFTEST_DEFAULT);

#ifdef CONFIG_SCHED_SELFTEST
static int exec_unshare_test(void){
	task*t=NULL;
	fd_table*old_files=NULL,*peer_files=NULL;
	signal_state*peer_signals=NULL;
	signal_handlers*old_handlers;
	unsigned failures=0;
	int r;
	if(!(t=task_new())||!(t->files=fdtable_new())||
		!(t->signals=signal_state_new())||
		!(peer_files=fdtable_ref(t->files))||
		!(peer_signals=signal_state_share_handlers(t->signals))){
		failures++;
		log_error("FAIL: cannot create the exec unshare fixture");
		goto out;
	}
	old_files=t->files;
	old_handlers=t->signals->handlers;
	signal_state_handlers_test_fail_state=t->signals;
	r=task_exec_unshare(t);
	if(r!=ENOMEM||t->files!=old_files||t->signals->handlers!=old_handlers){
		failures++;
		log_error("FAIL: failed exec unshare partially replaced shared state");
	}
	r=task_exec_unshare(t);
	if(r||t->files==old_files||t->signals->handlers==old_handlers||
		t->signals->handlers==peer_signals->handlers){
		failures++;
		log_error("FAIL: successful exec unshare did not publish both private tables");
	}
out:
	signal_state_handlers_test_fail_state=NULL;
	if(peer_files)fdtable_unref(peer_files);
	if(peer_signals)signal_state_free(peer_signals);
	if(t)task_free(t);
	return misc_result("exec state unshare",2,failures);
}

REGISTER_DRIVER_SELFTEST(misc_exec_unshare,"review-misc-exec-unshare",
	"exec stages fd and signal tables before publishing either",
	exec_unshare_test,SELFTEST_DEFAULT);
#endif

static int exec_files_test(void){
	int r=misc_run_user_probe("review-misc-exec-files","--exec-files-parent");
	return misc_result("exec shared descriptor table",1,r?1:0);
}

REGISTER_DRIVER_SELFTEST(misc_exec_files,"review-misc-exec-files",
	"exec unshares a descriptor table before closing close-on-exec entries",
	exec_files_test,SELFTEST_DEFAULT);

static int exec_sighand_test(void){
	int r=misc_run_user_probe("review-misc-exec-sighand","--exec-sighand-parent");
	return misc_result("exec shared signal handlers",1,r?1:0);
}

REGISTER_DRIVER_SELFTEST(misc_exec_sighand,"review-misc-exec-sighand",
	"exec unshares CLONE_SIGHAND handlers before resetting dispositions",
	exec_sighand_test,SELFTEST_DEFAULT);

static int futex_timeout_worker(void*argument){
	futex_timeout_state*state=argument;
	task*current=task_current();
	if(!current)return EINVAL;
	current->mm=mm_ref(state->mm);
	state->result=(int)syscall_dispatch(SYS_futex,state->address,FUTEX_WAIT,
		0,state->timeout,0,0);
	current->mm=NULL;
	mm_unref(state->mm);
	return 0;
}

static void futex_timeout_prepared(mm_struct*mm,void*data){
	futex_timeout_state*state=data;
	task*current=task_current();
	(void)mm;
	state->deadline=current?current->wake_at:0;
	__atomic_store_n(&state->prepared,true,__ATOMIC_RELEASE);
}

static int futex_timeout_test(void){
	futex_timeout_state state={0};
	struct{
		intn_t tv_sec;
		intn_t tv_nsec;
	}timeout={18446744073709551LL,616000000};
	task*worker=NULL;
	bool started=false,sleeping=false,prepared=false;
	int code=-1,joined=0;
	unsigned failures=0;
	state.mm=mm_new();
	state.address=0x3c400000;
	state.timeout=0x3c401000;
	if(!state.mm||mm_map_area(state.mm,state.address,PAGE_SIZE,
		VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)!=0||
		mm_map_area(state.mm,state.timeout,PAGE_SIZE,
		VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)!=0||
		mm_copy_to_user(state.mm,state.timeout,&timeout,sizeof(timeout))!=0){
		failures++;
		log_error("FAIL: cannot create the futex timeout fixture");
		goto out;
	}
	state.mm->futex_test_prepared=futex_timeout_prepared;
	state.mm->futex_test_data=&state;
	if(!(worker=task_create_kernel_ex("review-misc-futex",futex_timeout_worker,
		&state,TASK_PRIORITY_DEFAULT,false))){
		failures++;
		log_error("FAIL: cannot create the futex timeout worker");
		goto out;
	}
	if(!(worker->signals=signal_state_new())||task_start(worker)){
		failures++;
		log_error("FAIL: cannot start the futex timeout worker");
		goto out;
	}
	started=true;
	for(unsigned i=0;i<1000;i++){
		if(__atomic_load_n(&state.prepared,__ATOMIC_ACQUIRE)){
			prepared=true;
			break;
		}
		task_msleep(1);
	}
	if(prepared){
		sched_lock_acquire();
		sleeping=worker->state==TASK_SLEEP&&state.deadline==UINT64_MAX&&
			worker->wake_at==UINT64_MAX;
		sched_lock_release();
	}
	if(!sleeping){
		failures++;
		log_error("FAIL: a huge futex timeout did not install its saturated deadline");
	}
out:
	if(worker){
		if(started){
			(void)signal_send(worker,SIGKILL,SI_KERNEL,0);
			joined=task_join(worker,&code);
			if(joined){
				failures++;
				log_error("FAIL: cannot stop the futex timeout worker: %d",joined);
			}
		}else task_free(worker);
	}
	mm_unref(state.mm);
	return misc_result("futex timeout conversion",2,failures);
}

REGISTER_DRIVER_SELFTEST(misc_futex_timeout,"review-misc-futex-timeout",
	"futex timeout conversion saturates instead of wrapping",
	futex_timeout_test,SELFTEST_DEFAULT);

#if defined(__aarch64__)
static int clock_nanosleep_test(void){
	int r=misc_run_user_probe("review-misc-clock-nanosleep","--clock-nanosleep-timens");
	return misc_result("clock_nanosleep time namespace",1,r?1:0);
}

REGISTER_DRIVER_SELFTEST(misc_clock_nanosleep,"review-misc-clock-nanosleep",
	"clock_nanosleep absolute deadlines use the task time namespace",
	clock_nanosleep_test,SELFTEST_DEFAULT);
#endif
