/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A task in an uninterruptible wait for I/O reaches no freeze point until
 * the block layer's workers complete it, so those must not stop first. The
 * completion is raised here only once every one of them is asleep.
 */
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include"../../task/sched/sched-private.h"
#undef TAG
#define TAG "handoff-io-test"

typedef struct handoff_io{
	gendisk disk;
	request_queue queue;
	work_struct waiter,completer;
	completion held,done;
	spinlock lock;
	bio*pending;
	bool hold;
	int status;
	uint8_t data[BLOCK_SECTOR_SIZE];
}handoff_io;

static int handoff_io_submit(gendisk*disk,bio*b){
	handoff_io*io=disk->private;
	if(!__atomic_load_n(&io->hold,__ATOMIC_ACQUIRE)){
		bio_endio(b,0);
		return 0;
	}
	io->pending=b;
	complete(&io->held);
	return 0;
}

static const block_device_operations handoff_io_ops={.submit=handoff_io_submit};

static void handoff_io_read(work_struct*work){
	handoff_io*io=container_of_work(work,handoff_io,waiter);
	bio_vec vec={.data=io->data,.len=sizeof(io->data)};
	bio b={.disk=&io->disk,.op=BIO_READ,.vecs=&vec,.vec_count=1,.bytes=sizeof(io->data)};
	io->status=submit_bio_wait(&b);
}

/* As a driver does whose completion runs in the block layer's worker. */
static void handoff_io_wait(work_struct*work){
	handoff_io*io=container_of_work(work,handoff_io,waiter);
	complete(&io->held);
	while(wait_for_completion_uninterruptible(&io->done)!=0)task_yield();
	io->status=0;
}

static void handoff_io_complete(work_struct*work){
	complete(&container_of_work(work,handoff_io,completer)->done);
}

static bool handoff_io_workers_asleep(void){
	bool asleep=true;
	list*l;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(!t->name||strncmp(t->name,"kworker/block-complete:",23))continue;
		if(t->oncpu||(t->state!=TASK_SLEEP&&t->state!=TASK_UNINTERRUPT))asleep=false;
	}while((l=list_next(l)));
	sched_lock_release();
	return asleep;
}

static int handoff_io_once(handoff_io*io,bool driver){
	sched_handoff*handoff=NULL;
	int r;
	io->status=EINPROGRESS;
	completion_init(&io->held,"handoff-io-held");
	completion_init(&io->done,"handoff-io-done");
	INIT_WORK(&io->waiter,driver?handoff_io_wait:handoff_io_read);
	INIT_WORK(&io->completer,handoff_io_complete);
	__atomic_store_n(&io->hold,!driver,__ATOMIC_RELEASE);
	queue_work(system_wq,&io->waiter);
	(void)selftest_wait_completion(&io->held);
	handoff=sched_handoff_prepare();
	if(!handoff){
		r=ENOMEM;
		goto out;
	}
	if((r=sched_handoff_begin(handoff,selftest_wait_budget()))||(r=sched_handoff_request_freeze(handoff)))goto out;
	selftest_wait_while_state(!handoff_io_workers_asleep(),"block completion workers awake %u",0U){
		task_msleep(1);
	}
out:;
	/* From interrupt context, where neither completion can run in place. */
	uintn_t flags=spinlock_lock_irqsave(&io->lock);
	if(driver)blk_queue_io_completion(&io->completer);
	else bio_endio(io->pending,0);
	spinlock_unlock_irqrestore(&io->lock,flags);
	if(!r)r=sched_handoff_freeze(handoff,2000);
	if(handoff){
		(void)sched_handoff_cancel(handoff);
		(void)sched_handoff_destroy(handoff);
	}
	(void)flush_work(&io->waiter);
	(void)flush_work(&io->completer);
	if(!r)r=io->status;
	if(r)log_error("FAIL: freeze with a %s waiting on a completion: %s",driver?"driver":"bio",strerror(r));
	return r;
}

static int handoff_io_selftest(void){
	handoff_io*io=zalloc(sizeof(*io));
	if(!io)return ENOMEM;
	spinlock_init(&io->lock);
	blk_queue_init(&io->queue);
	io->disk.dev=makedev(243,96);
	io->disk.capacity=8U;
	io->disk.queue=&io->queue;
	io->disk.ops=&handoff_io_ops;
	io->disk.private=io;
	io->disk.no_partition_scan=true;
	strlcpy(io->disk.name,"handoff-io",sizeof(io->disk.name));
	int r=add_disk(&io->disk);
	if(r){
		free(io);
		return r;
	}
	blk_disk_probe_stop(&io->disk);
	r=handoff_io_once(io,false);
	int driver=handoff_io_once(io,true);
	__atomic_store_n(&io->hold,false,__ATOMIC_RELEASE);
	/* A disk still registered keeps pointing at the fixture. */
	if(!del_disk(&io->disk))free(io);
	return r?:driver;
}

REGISTER_DRIVER_SELFTEST(handoff_io,"handoff-io",
	"a freeze waits for block I/O in flight",handoff_io_selftest,SELFTEST_DEFAULT);
