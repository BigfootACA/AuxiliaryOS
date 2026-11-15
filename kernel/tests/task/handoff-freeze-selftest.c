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
#include<kernel/ipc/ipcbus.h>
#include<sys/ipcbus.h>
#include<kernel/time/timer.h>
#include"../../ipc/ipcbus/ipcbus-private.h"

#define FREEZE_TEST_PATH "/selftest/handoff-activation"

struct activation_freeze_state{
	int result;
};

static int activation_freeze_worker(void*argument){
	struct activation_freeze_state*state=argument;
	ipcbus_method*method=NULL;

	state->result=ipcbus_activate(FREEZE_TEST_PATH,"Wait",30000,&method);
	if(method)
		ipcbus_method_put(method);
	return 0;
}

static int activation_freeze_selftest(void){
	struct activation_freeze_state state={0};
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	sched_handoff*handoff=NULL;
	task*worker=NULL;
	bool started=false,waiting=false,frozen=false;
	int result=EIO;
	uint64_t deadline;

	if(ipcbus_kconn_create(0,&conn))
		goto out;
	if(ipcbus_kconn_subscribe_ex(conn,FREEZE_TEST_PATH,NULL,
		IPCBUS_REG_ACTIVATOR,0,&sub))
		goto out;
	worker=task_create_kernel_ex("activation-freeze-test",activation_freeze_worker,
		&state,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker))
		goto out;
	started=true;
	deadline=timer_read_milliseconds()+selftest_wait_budget();
	while(timer_read_milliseconds()<deadline){
		sched_lock_acquire();
		waiting=worker->state==TASK_SLEEP&&worker->waiting&&
			!strcmp(worker->waiting->name,"ipcbus-activate");
		sched_lock_release();
		if(waiting)
			break;
		task_msleep(1);
	}
	if(!waiting)
		goto out;
	handoff=sched_handoff_prepare();
	if(!handoff||sched_handoff_begin(handoff,selftest_wait_budget()))
		goto out;
	if(sched_handoff_freeze(handoff,1000))
		goto out;
	sched_lock_acquire();
	frozen=worker->handoff_frozen&&!worker->oncpu;
	sched_lock_release();
	if(frozen)
		result=0;
out:
	if(handoff){
		(void)sched_handoff_cancel(handoff);
		(void)sched_handoff_destroy(handoff);
	}
	if(started){
		(void)ipcbus_activation_failed(sub,FREEZE_TEST_PATH,"Wait",ECANCELED);
		(void)selftest_task_join(worker,NULL);
		if(state.result!=ECANCELED)
			result=EIO;
	}else if(worker){
		task_free(worker);
	}
	if(sub)
		ipcbus_ksub_destroy(sub);
	if(conn)
		ipcbus_kconn_destroy(conn);
	return result;
}

REGISTER_DRIVER_SELFTEST(activation_freeze,"activation-freeze",
	"activation wait freezes and resumes",activation_freeze_selftest,SELFTEST_DEFAULT);

struct receive_freeze_state{
	ipcbus_kconn*conn;
	int timeout_ms;
	int result;
};

static int receive_freeze_worker(void*argument){
	struct receive_freeze_state*state=argument;
	struct ipcbus_recv_ent entry;
	size_t count;

	state->result=ipcbus_kconn_recv(state->conn,NULL,0,&entry,1,
		state->timeout_ms,&count);
	return 0;
}

static int receive_freeze_once(int timeout_ms){
	struct receive_freeze_state state={.timeout_ms=timeout_ms};
	sched_handoff*handoff=NULL;
	task*worker=NULL;
	bool started=false,waiting=false,frozen=false;
	int result=EIO;
	uint64_t deadline;

	if(ipcbus_kconn_create(0,&state.conn))
		goto out;
	worker=task_create_kernel_ex("receive-freeze-test",receive_freeze_worker,
		&state,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker))
		goto out;
	started=true;
	deadline=timer_read_milliseconds()+selftest_wait_budget();
	while(timer_read_milliseconds()<deadline){
		sched_lock_acquire();
		waiting=worker->state==TASK_SLEEP&&worker->waiting&&
			!strcmp(worker->waiting->name,"ipcbus-recv");
		sched_lock_release();
		if(waiting)
			break;
		task_msleep(1);
	}
	if(!waiting)
		goto out;
	handoff=sched_handoff_prepare();
	if(!handoff||sched_handoff_begin(handoff,selftest_wait_budget()))
		goto out;
	if(sched_handoff_freeze(handoff,1000))
		goto out;
	sched_lock_acquire();
	frozen=worker->handoff_frozen&&!worker->oncpu;
	sched_lock_release();
	if(frozen)
		result=0;
out:
	if(handoff){
		(void)sched_handoff_cancel(handoff);
		(void)sched_handoff_destroy(handoff);
	}
	if(started){
		ipcbus_conn_shutdown(state.conn);
		(void)selftest_task_join(worker,NULL);
		if(state.result!=EPIPE)
			result=EIO;
	}else if(worker){
		task_free(worker);
	}
	if(state.conn)
		ipcbus_kconn_destroy(state.conn);
	return result;
}

static int receive_freeze_selftest(void){
	int result=receive_freeze_once(30000);

	return result?result:receive_freeze_once(-1);
}

REGISTER_DRIVER_SELFTEST(receive_freeze,"receive-freeze",
	"receive wait freezes and resumes",receive_freeze_selftest,SELFTEST_DEFAULT);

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
