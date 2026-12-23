/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A process one thread ends while another is in execve: it ends by the status
 * of the exit, on the leader it had, however far the exec has come.
 */
#define TAG "exec-group-exit"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/pidfd.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include"../../../task/sched/exec-test.h"
#include"../../../task/signal/signal-group.h"

#define EXIT_STATUS 7

enum exit_at{
	EXIT_BEFORE,
	EXIT_BEGUN,
	EXIT_MARKED,
	EXIT_POINTS,
};

enum{LEADER,EXITER,EXECER,THREADS};

typedef struct exec_exit_state{
	enum exit_at at;
	task*threads[THREADS];
	volatile unsigned exit_go;
	volatile unsigned exec_go;
	volatile unsigned abort;
}exec_exit_state;

static bool exec_exit_wait(exec_exit_state*s,volatile unsigned*go){
	while(!__atomic_load_n(go,__ATOMIC_ACQUIRE)){
		if(__atomic_load_n(&s->abort,__ATOMIC_ACQUIRE))return false;
		task_msleep(1);
	}
	return true;
}

static int exec_exit_leader(void*argument){
	(void)argument;
	while(!signal_pending_fatal(task_current()))task_msleep(1);
	task_exit_signal(SIGKILL);
}

// takes no notice of being killed, as one already in exit_group would not
static int exec_exit_exiter(void*argument){
	exec_exit_state*s=argument;
	if(exec_exit_wait(s,&s->exit_go))task_exit_group(EXIT_STATUS);
	return 0;
}

static int exec_exit_execer(void*argument){
	exec_exit_state*s=argument;
	return exec_exit_wait(s,&s->exec_go)?task_exec_kill_threads(task_current()):0;
}

static void exec_exit_hook(task*self,bool marked,void*context){
	exec_exit_state*s=context;
	if(self!=s->threads[EXECER]||s->at!=(marked?EXIT_MARKED:EXIT_BEGUN))return;
	__atomic_store_n(&s->exit_go,1,__ATOMIC_RELEASE);
	selftest_wait_while_state(!__atomic_load_n(&s->threads[LEADER]->group_exited,__ATOMIC_ACQUIRE),
		"at=%u",(unsigned)s->at)task_msleep(1);
}

static int exec_exit_case(enum exit_at at){
	static runnable_t*const entries[THREADS]={exec_exit_leader,exec_exit_exiter,exec_exit_execer};
	exec_exit_state s={.at=at};
	task*leader,*held=NULL,*seen;
	file*pidfd=NULL;
	pid_t pid;
	bool kept,status;
	int i,started=0,code=0,result=ENOMEM;
	for(i=0;i<THREADS;i++){
		task*t=task_create_kernel_ex("exec-group-exit",entries[i],&s,TASK_PRIORITY_DEFAULT,false);
		if(!(s.threads[i]=t)||!(t->signals=signal_state_new()))goto out;
		if(i==LEADER)continue;
		t->tgid=s.threads[LEADER]->tgid;
		if(task_group_join(t,s.threads[LEADER]->group))goto out;
	}
	leader=s.threads[LEADER];
	pid=leader->pid;
	held=task_get(leader);
	if(!(pidfd=pidfd_file_new(task_get(leader))))goto out;
	for(;started<THREADS;started++)if((result=task_start(s.threads[started])))goto out;
	exec_test_set_hook(exec_exit_hook,&s);
	if(at==EXIT_BEFORE){
		__atomic_store_n(&s.exit_go,1,__ATOMIC_RELEASE);
		selftest_task_join(s.threads[EXITER],NULL);
	}
	__atomic_store_n(&s.exec_go,1,__ATOMIC_RELEASE);
	selftest_task_join(s.threads[EXECER],&code);
	if(at!=EXIT_BEFORE)selftest_task_join(s.threads[EXITER],NULL);
	exec_test_set_hook(NULL,NULL);
	sched_lock_acquire();
	kept=held->pid==pid&&!held->reaped;
	status=held->group_exited&&held->group_exit_code==EXIT_STATUS&&!held->group_exit_signal;
	sched_lock_release();
	seen=pidfd_get_task(pidfd);
	result=code==EAGAIN&&kept&&status&&seen==held?0:EIO;
	if(result)log_error("FAIL: at=%u exec=%d leader kept=%u status=%u code=%d signal=%d pidfd=%u",(unsigned)at,code,
		kept,status,held->group_exit_code,held->group_exit_signal,seen==held);
	task_put(seen);
	// an exec that took its place has reaped it
	if(kept)selftest_task_join(leader,NULL);
	file_unref(pidfd);
	task_put(held);
	return result;
out:
	__atomic_store_n(&s.abort,1,__ATOMIC_RELEASE);
	if(started>LEADER)signal_send(s.threads[LEADER],SIGKILL,SI_KERNEL,0);
	for(i=0;i<THREADS;i++){
		if(i<started)selftest_task_join(s.threads[i],NULL);
		else if(s.threads[i])task_free(s.threads[i]);
	}
	if(pidfd)file_unref(pidfd);
	if(held)task_put(held);
	return result;
}

static int exec_group_exit_selftest(void){
	int result=0,r;
	if(!sched_is_enabled())return ENOTSUP;
	for(unsigned at=0;at<EXIT_POINTS;at++)if((r=exec_exit_case(at)))result=r;
	return result;
}

REGISTER_DRIVER_SELFTEST(exec_group_exit,"exec-group-exit",
	"exit_group during execve keeps the leader and its exit status",
	exec_group_exit_selftest,SELFTEST_DEFAULT);
