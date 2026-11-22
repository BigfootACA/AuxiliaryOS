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
#include<kernel/task/signal.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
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

static int misc_result(const char*name,unsigned checks,unsigned failures){
	log_info("%s: %u checks, %u failures",name,checks,failures);
	return failures?EIO:0;
}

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
	joined=task_join(child,&code);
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
		if(t->all.prev||t->all.next)list_obj_strip(&sched_tasks,&t->all);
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

static int exec_files_test(void){
	int r=misc_run_user_probe("review-misc-exec-files","--exec-files-parent");
	return misc_result("exec shared descriptor table",1,r?1:0);
}

REGISTER_DRIVER_SELFTEST(misc_exec_files,"review-misc-exec-files",
	"exec unshares a descriptor table before closing close-on-exec entries",
	exec_files_test,SELFTEST_DEFAULT);
