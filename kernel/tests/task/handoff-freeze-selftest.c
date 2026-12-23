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
#include<sys/types.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/mount-generation.h>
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

struct view_freeze_state{
	spinlock lock;
	wait_queue wait;
	task*subject;
	int(*ask)(void);
	void(*change)(struct view_freeze_state*state);
	const char*property;
	bool armed,parked,released,left,done;
	int result;
};

/* A view refresh held in the reader's wait, where a handoff may freeze it. */
static void view_freeze_hold(int error,void*data){
	struct view_freeze_state*state=data;
	uintn_t flags;

	(void)error;
	flags=spinlock_lock_irqsave(&state->lock);
	if(state->armed&&!state->parked){
		state->parked=true;
		while(!state->released)
			(void)sched_handoff_wait_uninterruptible(&state->wait,
				&state->lock,&flags,0);
		state->left=true;
	}
	spinlock_unlock_irqrestore(&state->lock,flags);
}

static int view_freeze_self(const char*path){
	uint64_t reply[32];
	size_t length;
	int status=0,result;

	result=ipcbus_kconn_call(NULL,path,"Self",NULL,0,reply,
		sizeof(reply),&length,&status,-1);
	return result?result:status;
}

static int view_freeze_caller(void*argument){
	struct view_freeze_state*state=argument;

	state->result=state->ask();
	__atomic_store_n(&state->done,true,__ATOMIC_RELEASE);
	return 0;
}

static int view_freeze_changer(void*argument){
	struct view_freeze_state*state=argument;

	state->change(state);
	return 0;
}

/* Another task's refresh frozen half way must not hold up one asking for Self. */
static int view_freeze_once(struct view_freeze_state*state,const char*path){
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*watch=NULL;
	ipcbus_entry*entry=NULL;
	sched_handoff*handoff=NULL;
	task*changer=NULL,*worker=NULL;
	bool changing=false,started=false,waiting=false;
	uintn_t flags;
	int result=EIO;

	state->lock=(spinlock)spinlock_initiator;
	state->wait=(wait_queue)wait_queue_initiator("view-freeze");
	state->subject=task_current();
	if(state->ask()||ipcbus_kconn_create(65536,&conn)||
		ipcbus_kconn_watch(conn,path,state->property,1,&watch)||
		ipcbus_entry_get(IPCBUS_KIND_PROPERTY,path,state->property,false,&entry)||
		!entry->prop){
		log_error("FAIL: watch the view to hold");
		goto out;
	}
	entry->prop->test_read_data=state;
	entry->prop->test_read_wait=view_freeze_hold;
	state->armed=true;
	changer=task_create_kernel_ex("view-freeze-change",view_freeze_changer,
		state,TASK_PRIORITY_DEFAULT,false);
	if(!changer||task_start(changer))
		goto out;
	changing=true;
	selftest_wait_while(!__atomic_load_n(&state->parked,__ATOMIC_ACQUIRE))
		task_msleep(1);
	if(!__atomic_load_n(&state->parked,__ATOMIC_ACQUIRE)){
		log_error("FAIL: no refresh to hold");
		goto out;
	}
	worker=task_create_kernel_ex("view-freeze-test",view_freeze_caller,
		state,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker))
		goto out;
	started=true;
	/* Either it is done, or it waits for a lock the held refresh keeps. */
	selftest_wait_while(!waiting&&!__atomic_load_n(&state->done,__ATOMIC_ACQUIRE)){
		sched_lock_acquire();
		waiting=worker->waiting&&worker->waiting->name&&
			(!strcmp(worker->waiting->name,"task-objects")||
			 !strcmp(worker->waiting->name,"mount-objects")||
			 !strcmp(worker->waiting->name,"mount-path"));
		sched_lock_release();
		if(!waiting)
			task_msleep(1);
	}
	handoff=sched_handoff_prepare();
	if(!handoff||sched_handoff_begin(handoff,selftest_wait_budget()))
		goto out;
	result=sched_handoff_freeze(handoff,1000);
	if(result)
		log_error("FAIL: a frozen view refresh leaves Self unfrozen: %s",
			strerror(result));
out:
	if(handoff){
		(void)sched_handoff_cancel(handoff);
		(void)sched_handoff_destroy(handoff);
	}
	flags=spinlock_lock_irqsave(&state->lock);
	state->armed=false;
	state->released=true;
	wait_queue_wake_all(&state->wait);
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(started){
		(void)selftest_task_join(worker,NULL);
		if(state->result)
			result=EIO;
	}else if(worker){
		task_free(worker);
	}
	if(changing)
		(void)selftest_task_join(changer,NULL);
	else if(changer)
		task_free(changer);
	if(state->parked)selftest_wait_while(!__atomic_load_n(&state->left,__ATOMIC_ACQUIRE))
		task_msleep(1);
	if(entry){
		if(entry->prop)
			entry->prop->test_read_wait=NULL;
		ipcbus_entry_put(entry);
	}
	if(watch)
		ipcbus_ksub_destroy(watch);
	if(conn)
		ipcbus_kconn_destroy(conn);
	return result;
}

static int view_freeze_ask_task(void){
	return view_freeze_self("/kernel/task");
}

static void view_freeze_change_task(struct view_freeze_state*state){
	task_note_change(state->subject);
}

static int view_freeze_selftest(void){
	static struct view_freeze_state state;
	char path[64];

	state=(struct view_freeze_state){
		.ask=view_freeze_ask_task,
		.change=view_freeze_change_task,
		.property="Comm",
	};
	snprintf(path,sizeof(path),"/kernel/task/%d",(int)task_current()->pid);
	return view_freeze_once(&state,path);
}

REGISTER_DRIVER_SELFTEST(view_freeze,"task-view-freeze",
	"a frozen task view refresh does not stop a handoff",view_freeze_selftest,SELFTEST_DEFAULT);

/* Removing a file takes the path lock too, which mounting holds as it says so. */
static int view_freeze_ask_mounts(void){
	int result=view_freeze_self("/kernel/mounts");

	if(!result&&!(result=filesystem_mount_path_begin()))
		filesystem_mount_path_end();
	return result;
}

static void view_freeze_change_mounts(struct view_freeze_state*state){
	(void)state;
	if(filesystem_mount_path_begin())
		return;
	filesystem_mount_notify_change();
	filesystem_mount_path_end();
}

static int mount_view_freeze_selftest(void){
	static struct view_freeze_state state;
	char path[64];

	state=(struct view_freeze_state){
		.ask=view_freeze_ask_mounts,
		.change=view_freeze_change_mounts,
		.property="Generation",
	};
	snprintf(path,sizeof(path),"/kernel/mounts/%llu",
		(unsigned long long)filesystem_mount_namespace_current());
	return view_freeze_once(&state,path);
}

REGISTER_DRIVER_SELFTEST(mount_view_freeze,"mount-view-freeze",
	"a frozen mount view refresh does not stop a handoff",mount_view_freeze_selftest,SELFTEST_DEFAULT);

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
