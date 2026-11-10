/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>

typedef struct busy_work{
	work_struct work;
	completion entered,release;
	bool done;
}busy_work;

typedef struct mkdir_request{
	mm_struct*mm;
	completion done;
	int result;
}mkdir_request;

static int mkdir_worker(void*opaque){
	mkdir_request*request=opaque;
	task*caller=task_current();
	mm_struct*original=caller->mm;
	caller->mm=request->mm;
	request->result=devfs_mkdir("pts");
	caller->mm=original;
	complete(&request->done);
	return 0;
}

static void occupy_system_worker(work_struct*work){
	busy_work*busy=container_of(work,busy_work,work);
	complete(&busy->entered);
	selftest_wait_completion(&busy->release);
	__atomic_store_n(&busy->done,true,__ATOMIC_RELEASE);
}

static int devtmpfs_worker_selftest(void){
	busy_work busy[4]={0};
	mm_struct*mm=mm_new();
	if(!mm)return ENOMEM;
	for(size_t i=0;i<ARRAY_SIZE(busy);i++){
		completion_init(&busy[i].entered,"devtmpfs-worker-entered");
		completion_init(&busy[i].release,"devtmpfs-worker-release");
		INIT_WORK(&busy[i].work,occupy_system_worker);
		if(!queue_work(system_wq,&busy[i].work))
			panic("selftest wait failed: devtmpfs worker gate queued; last gate=%zu queue_result=0",i);
	}
	/* Queued gates cover every system worker before a later request. */
	selftest_wait_completion(&busy[0].entered);
	mkdir_request request={.mm=mm,.done=completion_initiator("devtmpfs-independent-mkdir"),.result=ENOMEM};
	task*worker=task_create_kernel_ex("devtmpfs-mkdir-test",mkdir_worker,&request,TASK_PRIORITY_DEFAULT,false);
	int result=worker?task_start(worker):ENOMEM;
	if(!result){
		selftest_wait_completion(&request.done);
		selftest_task_join(worker,NULL);
		result=request.result;
	}else if(worker)task_free(worker);
	bool held=true;
	for(size_t i=0;i<ARRAY_SIZE(busy);i++)
		held&=!__atomic_load_n(&busy[i].done,__ATOMIC_ACQUIRE);
	for(size_t i=0;i<ARRAY_SIZE(busy);i++)complete(&busy[i].release);
	for(size_t i=0;i<ARRAY_SIZE(busy);i++)flush_work(&busy[i].work);
	mm_unref(mm);
	bool good=held&&!result;
	log_info("devtmpfs worker self test: %s (%zu worker gates queued)",good?"PASS":"FAIL",ARRAY_SIZE(busy));
	return good?0:EIO;
}
REGISTER_DRIVER_SELFTEST(devtmpfs_worker,"devtmpfs-worker","device nodes have an independent worker",devtmpfs_worker_selftest,SELFTEST_DEFAULT);
