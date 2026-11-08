/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

typedef struct busy_work{
	work_struct work;
	bool started,done;
}busy_work;

static void occupy_system_worker(work_struct*work){
	busy_work*busy=container_of(work,busy_work,work);
	__atomic_store_n(&busy->started,true,__ATOMIC_RELEASE);
	task_msleep(1500);
	__atomic_store_n(&busy->done,true,__ATOMIC_RELEASE);
}

static int devtmpfs_worker_selftest(void){
	busy_work busy[4]={0};
	task*caller=task_current();
	mm_struct*original=caller->mm,*mm=mm_new();
	if(!mm)return ENOMEM;
	for(size_t i=0;i<ARRAY_SIZE(busy);i++){
		INIT_WORK(&busy[i].work,occupy_system_worker);
		queue_work(system_wq,&busy[i].work);
	}
	uint64_t deadline=timer_read_milliseconds()+5000;
	bool started=false;
	while(timer_read_milliseconds()<deadline){
		started=true;
		for(size_t i=0;i<ARRAY_SIZE(busy);i++)
			started&=__atomic_load_n(&busy[i].started,__ATOMIC_ACQUIRE);
		if(started)break;
		task_msleep(1);
	}
	caller->mm=mm;
	uint64_t begin=timer_read_milliseconds();
	int result=devfs_mkdir("pts");
	uint64_t elapsed=timer_read_milliseconds()-begin;
	caller->mm=original;
	for(size_t i=0;i<ARRAY_SIZE(busy);i++)
		while(!__atomic_load_n(&busy[i].done,__ATOMIC_ACQUIRE))task_msleep(1);
	mm_unref(mm);
	bool good=started&&!result&&elapsed<1000;
	log_info("devtmpfs worker self test: %s (%u ms)",good?"PASS":"FAIL",(unsigned)elapsed);
	return good?0:EIO;
}
REGISTER_DRIVER_SELFTEST(devtmpfs_worker,"devtmpfs-worker","device nodes have an independent worker",devtmpfs_worker_selftest,SELFTEST_DEFAULT);
