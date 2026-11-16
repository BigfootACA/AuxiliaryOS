/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "procfs-shared-test"
#include"../../fs/procfs/procfs/procfs-private.h"
#include<kernel/fs/filesystem.h>
#include<kernel/task/signal.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<stdio.h>

typedef struct procfs_reader{
	file*proc;
	task*task;
	completion done;
	int status;
}procfs_reader;

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
	return good;
}

static bool task_sleeping(task*t){
	bool sleeping;
	sched_lock_acquire();
	sleeping=t&&t->state==TASK_SLEEP;
	sched_lock_release();
	return sleeping;
}

static int procfs_shared_reader(void*context){
	procfs_reader*reader=context;
	char buffer[64];
	size_t count=0;
	reader->status=file_read(reader->proc,buffer,sizeof(buffer),&count);
	file_unref(reader->proc);
	reader->proc=NULL;
	complete(&reader->done);
	return reader->status;
}

static int start_reader(procfs_reader*reader,file*source){
	int result;
	reader->proc=file_ref(source);
	completion_init(&reader->done,"procfs-shared-done");
	reader->task=task_create_kernel_ex("procfs-shared",procfs_shared_reader,
		reader,TASK_PRIORITY_DEFAULT,false);
	if(!reader->task)return ENOMEM;
	reader->task->signals=signal_state_new();
	if(!reader->task->signals){
		task_free(reader->task);
		reader->task=NULL;
		return ENOMEM;
	}
	result=task_start(reader->task);
	if(result){
		task_free(reader->task);
		reader->task=NULL;
		file_unref(reader->proc);
		reader->proc=NULL;
	}
	return result;
}

static int procfs_shared_selftest(void){
	procfs_reader interrupted={0},blocked={0};
	char path[64];
	file*source=NULL;
	proc_node*node=NULL;
	int code=-1,join_result=-1,lock_result=-1;
	passed=failed=0;
	snprintf(path,sizeof(path),"/proc/%d/status",(int)task_current()->pid);
	if(!check(!file_open(NULL,&source,path,FILE_READ),
		"open a shared proc snapshot descriptor"))goto out;
	node=source->userdata;
	if(!check(node&&node->kind==PROC_PID_STATUS,
		"identify the shared proc snapshot node"))goto out;
	lock_result=mutex_lock(&node->text_lock);
	if(!check(!lock_result,"hold the shared proc snapshot lock"))goto out;
	if(!check(!start_reader(&interrupted,source),
		"start a reader waiting for the shared lock"))goto unlock;
	selftest_wait_loop("shared proc reader waits on the snapshot lock"){
		if(task_sleeping(interrupted.task))break;
		task_msleep(1);
	}
	if(!check(!signal_send(interrupted.task,SIGUSR1,SI_KERNEL,0),
		"signal a reader waiting on the shared lock"))goto unlock;
	selftest_wait_completion(&interrupted.done);
	join_result=selftest_task_join(interrupted.task,&code);
	check(!join_result&&code==EINTR&&interrupted.status==EINTR,
		"the interrupted reader returns EINTR without unlocking");
	interrupted.task=NULL;
	if(!check(!start_reader(&blocked,source),
		"start a third reader sharing the snapshot"))goto unlock;
	selftest_wait_loop("third reader observes the lock still held"){
		if(!blocked.task)break;
		if(__atomic_load_n(&blocked.done.done,__ATOMIC_ACQUIRE)||
			task_sleeping(blocked.task))break;
		task_msleep(1);
	}
	check(blocked.task&&!blocked.done.done&&task_sleeping(blocked.task),
		"the interrupted reader did not release another owner's lock");
unlock:
	mutex_unlock(&node->text_lock);
	if(blocked.task&&!blocked.done.done){
		signal_send(blocked.task,SIGKILL,SI_KERNEL,0);
		selftest_task_join(blocked.task,NULL);
		blocked.task=NULL;
	}else if(blocked.task){
		join_result=selftest_task_join(blocked.task,&code);
		check(!join_result&&!code&&blocked.status==0,
			"the third reader completes after the owner unlocks");
	}
out:
	if(interrupted.task){
		signal_send(interrupted.task,SIGKILL,SI_KERNEL,0);
		selftest_task_join(interrupted.task,NULL);
		interrupted.task=NULL;
	}
	if(source)file_unref(source);
	log_info("procfs shared self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(procfs_shared,"procfs-shared",
	"shared proc descriptors preserve lock ownership",procfs_shared_selftest,SELFTEST_DEFAULT);
