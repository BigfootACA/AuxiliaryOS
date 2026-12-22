/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A task in an uninterruptible wait for I/O reaches no freeze point until
 * the block layer's workers complete it, so those must not stop first. The
 * completion is raised here once the freeze has begun and every one of
 * them is asleep, by a task that stops late as they do. And the workers
 * that sleep in a flush must not be the ones its completion runs in.
 */
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include<sys/types.h>
#include<stdio.h>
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

/* More than the workers of one block layer queue. */
#define FLUSH_DISKS 10U

typedef struct handoff_io{
	gendisk disk;
	request_queue queue;
	work_struct waiter,completer;
	completion held,done;
	spinlock lock;
	sched_handoff*handoff;
	bio*pending;
	bool hold,driver,raised,abort;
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
		if(!t->name||strncmp(t->name,"kworker/block-",14))continue;
		if(t->oncpu||(t->state!=TASK_SLEEP&&t->state!=TASK_UNINTERRUPT))asleep=false;
	}while((l=list_next(l)));
	sched_lock_release();
	return asleep;
}

/* From interrupt context, where neither completion can run in place. */
static void handoff_io_raise(handoff_io*io){
	uintn_t flags=spinlock_lock_irqsave(&io->lock);
	if(io->driver)blk_queue_io_completion(&io->completer);
	else bio_endio(io->pending,0);
	io->raised=true;
	spinlock_unlock_irqrestore(&io->lock,flags);
}

static int handoff_io_trigger(void*arg){
	handoff_io*io=arg;
	sched_handoff_info info={0};
	while(!__atomic_load_n(&io->abort,__ATOMIC_ACQUIRE)){
		if(!sched_handoff_query(io->handoff,&info)&&info.state==SCHED_HANDOFF_FREEZING&&handoff_io_workers_asleep()){
			handoff_io_raise(io);
			break;
		}
		task_msleep(1);
	}
	__atomic_store_n(&task_current()->handoff_busy,false,__ATOMIC_RELEASE);
	return 0;
}

static int handoff_io_once(handoff_io*io,bool driver){
	int r;
	io->status=EINPROGRESS;
	io->driver=driver;
	io->raised=false;
	io->abort=false;
	completion_init(&io->held,"handoff-io-held");
	completion_init(&io->done,"handoff-io-done");
	INIT_WORK(&io->waiter,driver?handoff_io_wait:handoff_io_read);
	INIT_WORK(&io->completer,handoff_io_complete);
	__atomic_store_n(&io->hold,!driver,__ATOMIC_RELEASE);
	queue_work(system_wq,&io->waiter);
	(void)selftest_wait_completion(&io->held);
	io->handoff=sched_handoff_prepare();
	task*trigger=io->handoff?
		task_create_kernel_ex("handoff-io-trigger",handoff_io_trigger,io,TASK_PRIORITY_HIGHEST,false):NULL;
	if(!trigger)r=ENOMEM;
	else{
		trigger->handoff_late=trigger->handoff_busy=true;
		/* No task starts once the handoff has begun. */
		if((r=task_start(trigger)))task_free(trigger);
		else{
			if(!(r=sched_handoff_begin(io->handoff,selftest_wait_budget())))r=sched_handoff_freeze(io->handoff,2000);
			__atomic_store_n(&io->abort,true,__ATOMIC_RELEASE);
			int joined=task_join(trigger,NULL);
			if(!r)r=joined;
		}
	}
	if(!io->raised)handoff_io_raise(io);
	if(io->handoff){
		(void)sched_handoff_cancel(io->handoff);
		(void)sched_handoff_destroy(io->handoff);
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

/* A disk whose flush is ended by a completion work, as virtio-blk's is. */
typedef struct flush_disk{
	gendisk disk;
	request_queue queue;
	work_struct completer;
	completion flushed;
	bio b;
	bio_vec vec;
	bio*pending;
	bool hold,finished,registered;
	uint8_t data[BLOCK_SECTOR_SIZE];
}flush_disk;

static int flush_disk_submit(gendisk*disk,bio*b){
	flush_disk*f=disk->private;
	if(__atomic_load_n(&f->hold,__ATOMIC_ACQUIRE))__atomic_store_n(&f->pending,b,__ATOMIC_RELEASE);
	else bio_endio(b,0);
	return 0;
}

static void flush_disk_complete(work_struct*work){
	complete(&container_of_work(work,flush_disk,completer)->flushed);
}

static int flush_disk_flush(gendisk*disk){
	flush_disk*f=disk->private;
	completion_reinit(&f->flushed);
	blk_queue_io_completion(&f->completer);
	while(wait_for_completion_uninterruptible(&f->flushed)!=0)task_yield();
	return 0;
}

static const block_device_operations flush_disk_ops={.submit=flush_disk_submit,.flush=flush_disk_flush};

static bool flush_disks_held(flush_disk*disks){
	for(unsigned i=0;i<FLUSH_DISKS;i++)if(!__atomic_load_n(&disks[i].pending,__ATOMIC_ACQUIRE))return false;
	return handoff_io_workers_asleep();
}

static void flush_disks_end(flush_disk*disks,spinlock*lock){
	uintn_t flags=spinlock_lock_irqsave(lock);
	for(unsigned i=0;i<FLUSH_DISKS;i++){
		bio*b=__atomic_exchange_n(&disks[i].pending,NULL,__ATOMIC_ACQ_REL);
		if(b)bio_endio(b,0);
	}
	spinlock_unlock_irqrestore(lock,flags);
}

static int flush_burst_selftest(void){
	flush_disk*disks=zalloc(FLUSH_DISKS*sizeof(*disks));
	spinlock lock;
	unsigned count,sent=0;
	int r=0;
	if(!disks)return ENOMEM;
	spinlock_init(&lock);
	for(count=0;count<FLUSH_DISKS;count++){
		flush_disk*f=&disks[count];
		blk_queue_init(&f->queue);
		completion_init(&f->flushed,"handoff-io-flush");
		INIT_WORK(&f->completer,flush_disk_complete);
		f->disk.dev=makedev(243,100+count);
		f->disk.capacity=8U;
		f->disk.queue=&f->queue;
		f->disk.ops=&flush_disk_ops;
		f->disk.private=f;
		f->disk.no_partition_scan=true;
		f->disk.write_caching=true;
		snprintf(f->disk.name,sizeof(f->disk.name),"handoff-flush%u",count);
		if((r=add_disk(&f->disk)))goto out;
		f->registered=true;
		blk_disk_probe_stop(&f->disk);
		f->hold=true;
	}
	/* FUA without the hardware bit: each completion is followed by a flush. */
	for(;sent<FLUSH_DISKS;sent++){
		flush_disk*f=&disks[sent];
		f->vec=(bio_vec){.data=f->data,.len=sizeof(f->data)};
		f->b=(bio){.disk=&f->disk,.op=BIO_WRITE,.opf=REQ_FUA,.vecs=&f->vec,.vec_count=1,.bytes=sizeof(f->data)};
		if((r=submit_bio(&f->b)))break;
	}
	for(unsigned ms=0;!r&&!flush_disks_held(disks);ms++){
		if(ms==5000)r=ETIMEDOUT;
		else task_msleep(1);
	}
	flush_disks_end(disks,&lock);
	for(unsigned i=0;i<sent;i++){
		disks[i].finished=!wait_for_completion_timeout(&disks[i].b.done,r?100:5000);
		if(!disks[i].finished)r=ETIMEDOUT;
	}
out:;
	bool gone=true;
	if(r)log_error("FAIL: %u parallel post-flushes: %s",FLUSH_DISKS,strerror(r));
	/* End what is left by hand, so that the workers come back. */
	for(unsigned i=0;i<sent;i++){
		for(unsigned n=0;!disks[i].finished&&n<500;n++){
			flush_disks_end(disks,&lock);
			for(unsigned j=0;j<sent;j++)complete(&disks[j].flushed);
			disks[i].finished=!wait_for_completion_timeout(&disks[i].b.done,10);
		}
		if(!disks[i].finished)gone=false;
	}
	for(unsigned i=0;i<FLUSH_DISKS;i++){
		flush_disk*f=&disks[i];
		if(!f->registered)continue;
		__atomic_store_n(&f->hold,false,__ATOMIC_RELEASE);
		if(del_disk(&f->disk))gone=false;
		(void)flush_work(&f->completer);
	}
	if(gone)free(disks);
	return r;
}

REGISTER_DRIVER_SELFTEST(flush_burst,"handoff-io-flush",
	"parallel post-flushes leave their completion a worker",flush_burst_selftest,SELFTEST_DEFAULT);

typedef struct completion_checkpoint_test{
	completion started,reached,ready;
	bool go,stop;
	int result;
}completion_checkpoint_test;

static int completion_checkpoint_worker(void*argument){
	completion_checkpoint_test*test=argument;
	complete(&test->started);
	while(!__atomic_load_n(&test->go,__ATOMIC_ACQUIRE))task_yield();
	test->result=wait_for_completion_handoff_timeout(&test->ready,100);
	complete(&test->reached);
	while(!__atomic_load_n(&test->stop,__ATOMIC_ACQUIRE))task_yield();
	return 0;
}

static int completion_checkpoint_selftest(void){
	completion_checkpoint_test test={0};
	sched_handoff*handoff;
	task*worker;
	int r,freeze=EIO,code=0;
	completion_init(&test.started,"completion-checkpoint-started");
	completion_init(&test.reached,"completion-checkpoint-reached");
	completion_init(&test.ready,"completion-checkpoint-ready");
	complete(&test.ready);
	handoff=sched_handoff_prepare();
	if(!handoff)return 0;
	worker=task_create_kernel_ex("completion-checkpoint",
		completion_checkpoint_worker,&test,TASK_PRIORITY_DEFAULT,false);
	if(!worker){
		(void)sched_handoff_destroy(handoff);
		return ENOMEM;
	}
	if((r=task_start(worker))!=0){
		task_free(worker);
		(void)sched_handoff_destroy(handoff);
		return r;
	}
	if((r=selftest_wait_completion(&test.started))!=0)goto out;
	if((r=sched_handoff_begin(handoff,selftest_wait_budget()))!=0)goto out;
	__atomic_store_n(&test.go,true,__ATOMIC_RELEASE);
	freeze=sched_handoff_freeze(handoff,selftest_wait_budget());
	(void)sched_handoff_cancel(handoff);
	if(!freeze&&selftest_wait_completion(&test.reached))r=EIO;
	__atomic_store_n(&test.stop,true,__ATOMIC_RELEASE);
	if(!r)r=task_join(worker,&code);
	if(!r&&code)r=code;
	(void)sched_handoff_destroy(handoff);
	return r?:((freeze||test.result)?EIO:0);
out:
	(void)sched_handoff_cancel(handoff);
	__atomic_store_n(&test.go,true,__ATOMIC_RELEASE);
	__atomic_store_n(&test.stop,true,__ATOMIC_RELEASE);
	(void)task_join(worker,&code);
	(void)sched_handoff_destroy(handoff);
	return r;
}

REGISTER_DRIVER_SELFTEST(completion_checkpoint,"completion-checkpoint",
	"handoff checkpoints run before an already completed timeout wait",
	completion_checkpoint_selftest,SELFTEST_DEFAULT);
