/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Block request core
 *
 */

#include<kernel/storage/block.h>
#include<kernel/fs/buffer.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/block-write-fence.h>
#include<kernel/crypt/crypto.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/ns/capable.h>
#include<platform.h>
#include<kernel/time/timer.h>
#include<kernel/fs/sysfs.h>
#include<kernel/soc/cpu.h>
#include<stdlib.h>
#include<stdio.h>

struct blk_range_claim{
	blk_range_claim*next;
	void*holder;
	sector_t start,end;
	bool shared;
	bool partition;
};

static gendisk*whole_disk(gendisk*d){
	while(d&&d->parent)d=d->parent;
	return d;
}

static int fence_check(bio*b,sector_t sectors){
	if(b->op!=BIO_WRITE&&b->op!=BIO_RESET)return 0;
	gendisk*root=whole_disk(b->disk);
	int r=0;
	spinlock_lock(&root->claim_lock);
	const blk_write_fence*fence=b->disk->write_fence;
	if(b->op==BIO_RESET){
		if(root->write_fence_count)r=EROFS;
	}else if(fence){
		unsigned unit=fence->unit_sectors;
		sector_t first=b->sector/unit,count=sectors/unit;
		if(b->holder!=fence->owner||b->sector%unit||sectors%unit||
			first>=fence->units||count>fence->units-first||
			(first<fence->guarded_units&&(count!=1||first!=fence->armed_unit)))r=EROFS;
		for(sector_t i=first;!r&&i<first+count;i++)
			if(!(fence->allowed[i/8]&(0x80U>>(i%8))))r=EROFS;
	}
	spinlock_unlock(&root->claim_lock);
	return r;
}
enum{
	BLK_REQUEST_QUEUED,
	BLK_REQUEST_IN_FLIGHT,
	BLK_REQUEST_COMPLETED,
	BLK_REQUEST_POSTFLUSH,
	BLK_REQUEST_FINISHED,
};

static void blk_bio_exit(gendisk*disk);
static int blk_bio_enter(gendisk*disk);

static void blk_wait_for_completion(completion*done){
	while(wait_for_completion_uninterruptible(done)!=0){
		if(sched_is_enabled())task_yield();
		else cpu_relax();
	}
}

#ifdef CONFIG_FULL_SELFTEST
static spinlock blk_test_hooks_lock=spinlock_initiator;
static task*blk_test_sched_off_task;
static void(*blk_test_queue_wake_hook)(request_queue*,bool,void*);
static void*blk_test_queue_wake_context;
static void(*blk_test_finish_bio_hook)(bio*,void*);
static void*blk_test_finish_bio_context;

bool blk_test_sched_enabled(void){
	task*t=task_current();
	return sched_is_enabled()&&
		(!t||t!=__atomic_load_n(&blk_test_sched_off_task,__ATOMIC_ACQUIRE));
}

void blk_test_set_sched_off(bool off){
	__atomic_store_n(&blk_test_sched_off_task,off?task_current():NULL,
		__ATOMIC_RELEASE);
}

void blk_test_set_queue_wake_hook(
	void(*hook)(request_queue*,bool,void*),void*context
){
	uintn_t flags=spinlock_lock_irqsave(&blk_test_hooks_lock);
	blk_test_queue_wake_hook=hook;
	blk_test_queue_wake_context=context;
	spinlock_unlock_irqrestore(&blk_test_hooks_lock,flags);
}

void blk_test_set_finish_bio_hook(void(*hook)(bio*,void*),void*context){
	uintn_t flags=spinlock_lock_irqsave(&blk_test_hooks_lock);
	blk_test_finish_bio_hook=hook;
	blk_test_finish_bio_context=context;
	spinlock_unlock_irqrestore(&blk_test_hooks_lock,flags);
}

static bool blk_sched_enabled(void){
	return blk_test_sched_enabled();
}
#else
static bool blk_sched_enabled(void){
	return sched_is_enabled();
}
#endif

static bool write_protected_range_owner(
	gendisk*d,sector_t start,sector_t count,void*owner,bool raw
);

static blk_cpu_stats*blk_stat_cpu(gendisk*disk){
	cpu*c=cpu_get_current();
	if(!disk||!disk->cpu_stats||!c||c->index>=CPU_MAX_COUNT)return NULL;
	return &disk->cpu_stats[c->index];
}

static uint64_t blk_stat_ticks_to_milliseconds_at(uint64_t ticks,uint64_t frequency){
	uint128_t milliseconds;
	if(!frequency)return 0;
	milliseconds=(uint128_t)ticks*1000/frequency;
	return milliseconds>UINT64_MAX?UINT64_MAX:(uint64_t)milliseconds;
}

static uint64_t blk_stat_ticks_to_milliseconds(uint64_t ticks){
	return blk_stat_ticks_to_milliseconds_at(ticks,timer_read_freq());
}

#ifdef CONFIG_FULL_SELFTEST
uint64_t blk_stat_test_ticks_to_milliseconds(
	uint64_t ticks,uint64_t frequency
){
	return blk_stat_ticks_to_milliseconds_at(ticks,frequency);
}
#endif

static void blk_stat_timing_update_locked(gendisk*disk){
	uint64_t now;
	if(!disk||!disk->stat_io_depth)return;
	now=timer_read_tick();
	disk->stat_time_in_queue+=(now-disk->stat_queued_updated)*disk->stat_io_depth;
	disk->stat_io_ticks+=now-disk->stat_queued_updated;
	disk->stat_queued_updated=now;
}

static void blk_stat_add(
	blk_cpu_stats*stats,bio_op op,uint64_t sectors,uint64_t ticks
){
	if(!stats)return;
	switch(op){
	case BIO_READ:
		stats->reads++,stats->read_sectors+=sectors,stats->read_ticks+=ticks;
		break;
	case BIO_WRITE:
		stats->writes++,stats->write_sectors+=sectors,stats->write_ticks+=ticks;
		break;
	case BIO_FLUSH:
		stats->flushes++,stats->flush_ticks+=ticks;
		break;
	case BIO_DISCARD:
		stats->discards++,stats->discard_sectors+=sectors,
			stats->discard_ticks+=ticks;
		break;
	case BIO_SECURE_ERASE:
		stats->writes++,stats->write_sectors+=sectors,
			stats->write_ticks+=ticks;
		break;
	case BIO_RESET:
		break;
	default:break;
	}
}

static int blk_stat_format(char*line,size_t size,const blk_stat_summary*stats){
	if(!line||!stats)return -EINVAL;
	return snprintf(line,size,
		"%8llu %8llu %8llu %8llu "
		"%8llu %8llu %8llu %8llu "
		"%8llu %8llu %8llu "
		"%8llu %8llu %8llu %8llu "
		"%8llu %8llu\n",
		(unsigned long long)stats->reads,
		(unsigned long long)stats->read_merges,
		(unsigned long long)stats->read_sectors,
		(unsigned long long)stats->read_ticks,
		(unsigned long long)stats->writes,
		(unsigned long long)stats->write_merges,
		(unsigned long long)stats->write_sectors,
		(unsigned long long)stats->write_ticks,
		(unsigned long long)stats->in_flight,
		(unsigned long long)stats->io_ticks,
		(unsigned long long)stats->total_ticks,
		(unsigned long long)stats->discards,
		(unsigned long long)stats->discard_merges,
		(unsigned long long)stats->discard_sectors,
		(unsigned long long)stats->discard_ticks,
		(unsigned long long)stats->flushes,
		(unsigned long long)stats->flush_ticks);
}

void blk_disk_stats_get(gendisk*disk,blk_stat_summary*stats){
	uintn_t flags;
	if(!disk||!stats)return;
	memzero(stats,sizeof(*stats));
	flags=spinlock_lock_irqsave(&disk->stat_lock);
	if(!disk->cpu_stats)goto out;
	blk_stat_timing_update_locked(disk);
	for(unsigned i=0;i<CPU_MAX_COUNT;i++){
		blk_cpu_stats*c=&disk->cpu_stats[i];
		stats->reads+=c->reads;
		stats->read_merges+=c->read_merges;
		stats->read_sectors+=c->read_sectors;
		stats->read_ticks+=c->read_ticks;
		stats->writes+=c->writes;
		stats->write_merges+=c->write_merges;
		stats->write_sectors+=c->write_sectors;
		stats->write_ticks+=c->write_ticks;
		stats->flushes+=c->flushes;
		stats->flush_ticks+=c->flush_ticks;
		stats->discards+=c->discards;
		stats->discard_sectors+=c->discard_sectors;
		stats->discard_ticks+=c->discard_ticks;
	}
	stats->in_flight=disk->stat_io_depth;
	stats->reads_in_flight=disk->stat_read_depth;
	stats->writes_in_flight=disk->stat_write_depth;
	stats->total_ticks=blk_stat_ticks_to_milliseconds(stats->read_ticks+
		stats->write_ticks+stats->discard_ticks+stats->flush_ticks);
	stats->read_ticks=blk_stat_ticks_to_milliseconds(stats->read_ticks);
	stats->write_ticks=blk_stat_ticks_to_milliseconds(stats->write_ticks);
	stats->discard_ticks=blk_stat_ticks_to_milliseconds(stats->discard_ticks);
	stats->flush_ticks=blk_stat_ticks_to_milliseconds(stats->flush_ticks);
	stats->io_ticks=blk_stat_ticks_to_milliseconds(disk->stat_io_ticks);
	stats->time_in_queue=blk_stat_ticks_to_milliseconds(disk->stat_time_in_queue);
out:
	spinlock_unlock_irqrestore(&disk->stat_lock,flags);
}

static int blk_stat_read(void*context,uint64_t offset,void*buffer,size_t size,size_t*done){
	gendisk*disk=context;
	blk_stat_summary stats;
	char line[17*21+1];
	int formatted;
	size_t length;
	if(!disk||!buffer||!done)RET(EINVAL);
	blk_disk_stats_get(disk,&stats);
	formatted=blk_stat_format(line,sizeof(line),&stats);
	if(formatted<0||(size_t)formatted>=sizeof(line))return EOVERFLOW;
	length=(size_t)formatted;
	if(offset>=length)*done=0;
	else *done=MIN(size,length-(size_t)offset),memcpy(buffer,line+(size_t)offset,*done);
	return 0;
}

static int blk_stat_get_size(void*context,size_t*size){
	blk_stat_summary stats;
	char line[17*21+1];
	if(!context||!size)RET(EINVAL);
	blk_disk_stats_get(context,&stats);
	int length=blk_stat_format(line,sizeof(line),&stats);
	if(length<0)return EOVERFLOW;
	*size=(size_t)length;
	return 0;
}

static int blk_inflight_read(void*context,uint64_t offset,void*buffer,size_t size,size_t*done){
	gendisk*disk=context;
	blk_stat_summary stats;
	char line[48];
	size_t length;
	if(!disk||!buffer||!done)RET(EINVAL);
	blk_disk_stats_get(disk,&stats);
	length=(size_t)snprintf(line,sizeof(line),"%8llu %8llu\n",
		(unsigned long long)stats.reads_in_flight,
		(unsigned long long)stats.writes_in_flight);
	if(offset>=length)*done=0;
	else *done=MIN(size,length-(size_t)offset),memcpy(buffer,line+(size_t)offset,*done);
	return 0;
}

static int blk_inflight_get_size(void*context,size_t*size){
	blk_stat_summary stats;
	char line[48];
	if(!context||!size)RET(EINVAL);
	blk_disk_stats_get(context,&stats);
	*size=(size_t)snprintf(line,sizeof(line),"%8llu %8llu\n",
		(unsigned long long)stats.reads_in_flight,
		(unsigned long long)stats.writes_in_flight);
	return 0;
}

static size_t blk_scheduler_render(gendisk*disk,char*line,size_t capacity){
	request_queue*q=disk?disk->queue:NULL;
	blk_scheduler scheduler;
	uintn_t flags;
	if(!q)return 0;
	flags=spinlock_lock_irqsave(&q->lock);
	scheduler=q->scheduler;
	spinlock_unlock_irqrestore(&q->lock,flags);
	if(scheduler==BLK_SCHED_MQ_DEADLINE)
		return (size_t)snprintf(line,capacity,"none [mq-deadline]\n");
	return (size_t)snprintf(line,capacity,"[none] mq-deadline\n");
}

static int blk_scheduler_read(void*context,uint64_t offset,void*buffer,size_t size,size_t*done){
	char line[32];
	size_t length;
	if(!context||!buffer||!done)RET(EINVAL);
	length=blk_scheduler_render(context,line,sizeof(line));
	if(offset>=length)*done=0;
	else *done=MIN(size,length-(size_t)offset),memcpy(buffer,line+(size_t)offset,*done);
	return 0;
}

static int blk_scheduler_get_size(void*context,size_t*size){
	char line[32];
	if(!context||!size)RET(EINVAL);
	*size=blk_scheduler_render(context,line,sizeof(line));
	return 0;
}

static int blk_scheduler_write(void*context,const void*buffer,size_t size){
	gendisk*disk=context;
	blk_scheduler scheduler;
	request_queue*q=disk?disk->queue:NULL;
	uintn_t flags;
	if(!q||!buffer)RET(EINVAL);
	if(!task_capable(task_current(),NS_CAP_SYS_ADMIN))RET(EACCES);
	if(size&&((const char*)buffer)[size-1]=='\n')size--;
	if(size==sizeof("none")-1&&!memcmp(buffer,"none",size))
		scheduler=BLK_SCHED_NONE;
	else if(size==sizeof("mq-deadline")-1&&!memcmp(buffer,"mq-deadline",size))
		scheduler=BLK_SCHED_MQ_DEADLINE;
	else RET(EINVAL);
	flags=spinlock_lock_irqsave(&q->lock);
	q->scheduler=scheduler,q->batch_remaining=0;
	spinlock_unlock_irqrestore(&q->lock,flags);
	return 0;
}

int blk_disk_enter_io(gendisk*d){
	int r=0;
	uintn_t flags;
	if(unlikely(!d))RET(EINVAL);
	flags=spinlock_lock_irqsave(&d->lifetime_lock);
	if(unlikely(!d->registered||d->removing))r=ENODEV;
	else if(unlikely(d->in_flight==UINT_MAX))r=EOVERFLOW;
	else d->in_flight++;
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	return r;
}

void blk_disk_exit_io(gendisk*d){
	uintn_t flags;
	if(unlikely(!d))return;
	flags=spinlock_lock_irqsave(&d->lifetime_lock);
	if(WARN_ON(!d->in_flight)){
		spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
		return;
	}
	if(!--d->in_flight)blk_disk_retry_release_locked(d);
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
}

void blk_disk_pin_io(gendisk*d){
	for(;d;d=d->parent){
		uintn_t flags=spinlock_lock_irqsave(&d->lifetime_lock);
		d->in_flight++;
		spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	}
}

void blk_disk_unpin_io(gendisk*d){
	while(d){
		gendisk*parent=d->parent;
		blk_disk_exit_io(d);
		d=parent;
	}
}

static void blk_queue_work(work_struct*work);
static void blk_progress_workfn(work_struct*work);
static void blk_complete_workfn(work_struct*work);
static void blk_queue_complete(request_queue*q);

#define BLK_DISPATCH_WORKERS 8U
#define BLK_COMPLETE_WORKERS 8U
#define BLK_PROGRESS_WORKERS 8U
#define BLK_IRQ_WORKERS 2U
#define BLK_WORKQUEUE_RETRY_MS 5000U

static workqueue*blk_dispatch_wq,*blk_complete_wq,*blk_progress_wq,*blk_irq_wq;
static spinlock blk_workqueue_retry_lock=spinlock_initiator;
static uint64_t blk_dispatch_retry_after,blk_complete_retry_after,
	blk_progress_retry_after,blk_irq_retry_after;

static void blk_ensure_workqueue(
	workqueue**slot,uint64_t*retry_after,const char*name,unsigned workers
){
	workqueue*wq=__atomic_load_n(slot,__ATOMIC_ACQUIRE);
	workqueue*expected=NULL;
	uint64_t now;
	uintn_t flags;
	if(likely(wq))return;
	now=timer_read_milliseconds();
	flags=spinlock_lock_irqsave(&blk_workqueue_retry_lock);
	if(now<*retry_after){
		spinlock_unlock_irqrestore(&blk_workqueue_retry_lock,flags);
		return;
	}
	*retry_after=now+BLK_WORKQUEUE_RETRY_MS;
	spinlock_unlock_irqrestore(&blk_workqueue_retry_lock,flags);
	/* A handoff freeze waits for I/O in flight, which these carry to its end. */
	if(!(wq=alloc_workqueue(name,WQ_HIGHPRI|WQ_FREEZE_LATE,workers))){
		log_warn("block: cannot allocate %s worker: %s; retrying after %u ms",
			name,strerror(errno),BLK_WORKQUEUE_RETRY_MS);
		return;
	}
	if(!__atomic_compare_exchange_n(
		slot,&expected,wq,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
	))destroy_workqueue(wq);
	else{
		flags=spinlock_lock_irqsave(&blk_workqueue_retry_lock);
		*retry_after=0;
		spinlock_unlock_irqrestore(&blk_workqueue_retry_lock,flags);
	}
}

static void blk_dispatch_ensure(void){
	blk_ensure_workqueue(&blk_dispatch_wq,&blk_dispatch_retry_after,
		"block-dispatch",BLK_DISPATCH_WORKERS);
	blk_ensure_workqueue(&blk_complete_wq,&blk_complete_retry_after,
		"block-complete",BLK_COMPLETE_WORKERS);
	blk_ensure_workqueue(&blk_progress_wq,&blk_progress_retry_after,
		"block-progress",BLK_PROGRESS_WORKERS);
	blk_ensure_workqueue(&blk_irq_wq,&blk_irq_retry_after,
		"block-irq",BLK_IRQ_WORKERS);
}

void blk_io_completion_prepare(void){
	if(blk_sched_enabled())blk_dispatch_ensure();
}

static void blk_queue_schedule(request_queue*q){
	workqueue*wq=__atomic_load_n(&blk_dispatch_wq,__ATOMIC_ACQUIRE);
	queue_work(wq?:system_highpri_wq,&q->work);
}

static void blk_queue_complete(request_queue*q){
	workqueue*wq=__atomic_load_n(&blk_complete_wq,__ATOMIC_ACQUIRE);
	queue_work(wq?:system_wq,&q->complete_work);
}

/* A queue of its own: block-complete workers sleep in flushes that these end. */
void blk_queue_io_completion(work_struct*work){
	workqueue*wq=__atomic_load_n(&blk_irq_wq,__ATOMIC_ACQUIRE);
	queue_work(wq?:system_wq,work);
}

static void blk_queue_progress(request_queue*q){
	workqueue*wq=__atomic_load_n(&blk_progress_wq,__ATOMIC_ACQUIRE);
	queue_work(wq?:system_highpri_wq,&q->progress_work);
}

void blk_queue_init(request_queue*q){
	if(unlikely(!q))return;
	spinlock_init(&q->lock);
	q->head=q->tail=q->completed_head=q->completed_tail=NULL;
	q->in_flight=0,q->queue_depth=1;
	q->scheduler=BLK_SCHED_NONE,q->batch_op=BIO_READ,q->batch_remaining=0;
	q->barrier_active=false;
	memzero(&q->limits,sizeof(q->limits));
	INIT_WORK(&q->work,blk_queue_work);
	INIT_WORK(&q->progress_work,blk_progress_workfn);
	INIT_WORK(&q->complete_work,blk_complete_workfn);
	q->dispatch_active=false;
	q->crypto_profile=NULL;
	q->crypto_passthrough=false;
}

static void blk_stat_merge_add(gendisk*disk,bio_op op){
	for(;disk;disk=disk->parent){
		uintn_t flags=spinlock_lock_irqsave(&disk->stat_lock);
		blk_cpu_stats*stats=blk_stat_cpu(disk);
		if(stats&&op==BIO_READ)stats->read_merges++;
		else if(stats&&op==BIO_WRITE)stats->write_merges++;
		spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	}
}

static request*blk_queue_remove_locked(request_queue*q,request*target){
	request**link=&q->head,*prev=NULL,*current;
	while((current=*link)){
		if(current==target){
			*link=current->next;
			if(q->tail==current)q->tail=prev;
			current->next=NULL;
			return current;
		}
		prev=current,link=&current->next;
	}
	return NULL;
}

static uint64_t blk_request_sort_sector(const request*r){
	uint64_t start=r->sector;
	gendisk*disk=r->bios?r->bios->disk:NULL;
	if(disk){
		if(disk->start_sector>UINT64_MAX-start)return UINT64_MAX;
		start+=disk->start_sector;
	}
	return start;
}

static request*blk_queue_best_sector_locked(
	request_queue*q,bio_op op,request*stop
){
	request*best=NULL;
	for(request*r=q->head;r&&r!=stop;r=r->next)
		if(r->op==op&&(!best||
			blk_request_sort_sector(r)<blk_request_sort_sector(best)))best=r;
	return best;
}

static request*blk_queue_pick_locked(request_queue*q){
	request*best=NULL,*expired=NULL,*barrier=NULL;
	uint64_t now,deadline;
	if(!q->head)return NULL;
	if(q->scheduler!=BLK_SCHED_MQ_DEADLINE){
		best=q->head;
		if(best->barrier&&q->in_flight)return NULL;
		q->head=best->next;
		if(!q->head)q->tail=NULL;
		best->next=NULL;
		return best;
	}
	for(request*r=q->head;r;r=r->next)
		if(r->barrier){barrier=r;break;}
	if(barrier==q->head){
		if(q->in_flight)return NULL;
		return blk_queue_remove_locked(q,barrier);
	}
	now=timer_read_tick(),deadline=timer_read_freq()/2U;
	if(deadline)for(request*r=q->head;r&&r!=barrier;r=r->next)
		if(now-r->queued_at>=deadline&&
			(!expired||r->queued_at<expired->queued_at))expired=r;
	if(expired){
		best=expired,q->batch_op=expired->op,q->batch_remaining=0;
	}else{
		if(q->batch_remaining)
			best=blk_queue_best_sector_locked(q,q->batch_op,barrier);
		if(best)q->batch_remaining--;
		else{
			best=blk_queue_best_sector_locked(q,BIO_READ,barrier);
			if(!best)best=blk_queue_best_sector_locked(q,BIO_WRITE,barrier);
			if(best)q->batch_op=best->op,q->batch_remaining=7;
		}
	}
	if(!best){
		request*oldest=NULL;
		for(request*r=q->head;r&&r!=barrier;r=r->next)
			if(!oldest||r->queued_at<oldest->queued_at)oldest=r;
		if(oldest){
			best=oldest;
			q->batch_remaining=0;
		}
	}
	if(best)return blk_queue_remove_locked(q,best);
	if(barrier&&!q->in_flight)return blk_queue_remove_locked(q,barrier);
	return NULL;
}

static void blk_stat_begin(bio*b);

static void blk_queue_wake_notify(request_queue*q,bool complete){
#ifdef CONFIG_FULL_SELFTEST
	void(*hook)(request_queue*,bool,void*);
	void*context;
	uintn_t flags=spinlock_lock_irqsave(&blk_test_hooks_lock);
	hook=blk_test_queue_wake_hook;
	context=blk_test_queue_wake_context;
	spinlock_unlock_irqrestore(&blk_test_hooks_lock,flags);
	if(unlikely(hook))hook(q,complete,context);
#else
	(void)q,(void)complete;
#endif
}

static void blk_enqueue_request(request*r){
	request_queue*q=r->queue;
	bio*b=r->bios;
	gendisk*disk=b->disk;
	task*t=task_current();
	r->dispatch=(bio){.disk=disk,.op=r->op,.bytes=r->bytes};
	r->queued_at=timer_read_tick();
	blk_stat_begin(&r->dispatch);
	blk_disk_pin_io(disk);
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	if(q->tail)q->tail->next=r;
	else q->head=r;
	q->tail=r;
	spinlock_unlock_irqrestore(&q->lock,flags);
	blk_queue_wake_notify(q,false);
	if(blk_sched_enabled()){
		if(t&&t->blk_dispatch_depth)blk_queue_progress(q);
		else blk_queue_schedule(q);
	}else blk_queue_work(&q->work);
	blk_disk_unpin_io(disk);
}

static bool blk_request_merge_vectors(request*dst,const request*src,bool front){
	size_t count=dst->vec_count+src->vec_count,capacity=dst->vec_capacity;
	const bio_vec*source=src->vecs?:src->bios->vecs;
	if(!dst->vecs||!source||count>capacity)return false;
	if(front){
		memmove(dst->vecs+src->vec_count,dst->vecs,
			dst->vec_count*sizeof(*dst->vecs));
		memcpy(dst->vecs,source,src->vec_count*sizeof(*dst->vecs));
	}else memcpy(dst->vecs+dst->vec_count,source,
		src->vec_count*sizeof(*dst->vecs));
	return true;
}

static bool blk_request_try_merge(request*dst,request*src){
	gendisk*disk;
	uint64_t dst_sectors,src_sectors,total_sectors;
	bool front;
	if(!dst->bios||!src->bios||dst->queue!=src->queue||
		dst->op!=src->op||(dst->op!=BIO_READ&&dst->op!=BIO_WRITE)||
		dst->opf!=src->opf||
		(dst->opf&(REQ_PREFLUSH|REQ_FUA|REQ_NOMERGE))||
		dst->bios->disk!=src->bios->disk||
		dst->bios->holder!=src->bios->holder||
		dst->bios->raw_write_unprotected!=src->bios->raw_write_unprotected||
		dst->bios->crypt_flags!=src->bios->crypt_flags||
		dst->bios->crypt_default_key_owner!=src->bios->crypt_default_key_owner||
		dst->crypt_ctx||src->crypt_ctx)return false;
	disk=dst->bios->disk;
	if((dst->bytes|src->bytes)%BLOCK_SECTOR_SIZE||
		dst->bytes>SIZE_MAX-src->bytes||
		dst->vec_count>SIZE_MAX-src->vec_count)return false;
	dst_sectors=dst->bytes/BLOCK_SECTOR_SIZE;
	src_sectors=src->bytes/BLOCK_SECTOR_SIZE;
	if(dst->sector<=UINT64_MAX-dst_sectors&&
		dst->sector+dst_sectors==src->sector)front=false;
	else if(src->sector<=UINT64_MAX-src_sectors&&
		src->sector+src_sectors==dst->sector)front=true;
	else return false;
	total_sectors=(dst->bytes+src->bytes)/BLOCK_SECTOR_SIZE;
	if(disk->queue->limits.max_sectors&&
		total_sectors>disk->queue->limits.max_sectors)return false;
	if(disk->queue->limits.max_segments&&
		dst->vec_count+src->vec_count>disk->queue->limits.max_segments)return false;
	if(!blk_request_merge_vectors(dst,src,front))return false;
	if(front)dst->sector=src->sector;
	dst->bytes+=src->bytes,dst->vec_count+=src->vec_count;
	dst->merged+=src->merged+1U;
	dst->bio_tail->bi_next=src->bios,dst->bio_tail=src->bio_tail;
	blk_stat_merge_add(disk,dst->op);
	free(src->vecs),free(src);
	return true;
}

static void blk_plug_add(blk_plug*plug,request*r){
	request*start=plug->head;
	for(request*current=plug->head;current;current=current->next)
		if(current->queue==r->queue&&current->barrier)start=current->next;
	for(request*current=start;current;current=current->next){
		if(blk_request_try_merge(current,r))return;
	}
	if(plug->tail)plug->tail->next=r;
	else plug->head=r;
	plug->tail=r;
	plug->count++;
}

#define BLK_PLUG_MAX_REQUESTS 32U

static spinlock blk_plug_owner_lock=spinlock_initiator;
static void blk_plug_flush(blk_plug*plug);
static void blk_plug_flush_chain(blk_plug*plug);

static void blk_plug_splice(blk_plug*from,blk_plug*to){
	request*r,*next;
	if(!from||!to)return;
	r=from->head,from->head=from->tail=NULL,from->count=0;
	while(r){
		next=r->next,r->next=NULL;
		if(to->count>=BLK_PLUG_MAX_REQUESTS)blk_plug_flush_chain(to);
		blk_plug_add(to,r);
		r=next;
	}
}

static void blk_plug_sort(blk_plug*plug){
	request**link=&plug->head;
	while(*link){
		request*current=*link,*best=current,**best_link=link;
		if(current->barrier){link=&current->next;continue;}
		for(request**scan=&current->next;*scan;scan=&(*scan)->next){
			request*candidate=*scan;
			if(candidate->queue==current->queue&&candidate->barrier)break;
			if(candidate->queue==current->queue&&
				blk_request_sort_sector(candidate)<blk_request_sort_sector(best))
				best=candidate,best_link=scan;
		}
		if(best==current)link=&current->next;
		else{
			*best_link=best->next;
			best->next=current;
			*link=best;
			link=&best->next;
		}
	}
	plug->tail=NULL;
	for(request*r=plug->head;r;r=r->next)plug->tail=r;
}

static void blk_plug_flush(blk_plug*plug){
	request*r,*next;
	if(!plug)return;
	blk_plug_sort(plug);
	r=plug->head,plug->head=plug->tail=NULL,plug->count=0;
	while(r){
		next=r->next,r->next=NULL;
		blk_enqueue_request(r);
		r=next;
	}
}

static void blk_plug_flush_chain(blk_plug*plug){
	if(!plug)return;
	if(plug->parent)blk_plug_flush_chain(plug->parent);
	blk_plug_flush(plug);
}

void blk_start_plug(blk_plug*plug){
	task*owner;
	if(!plug)return;
	owner=task_current();
	if(!blk_sched_enabled())owner=NULL;
	spinlock_lock(&blk_plug_owner_lock);
	*plug=(blk_plug){.owner=owner,
		.parent=owner?__atomic_load_n(&owner->blk_plug,__ATOMIC_ACQUIRE):NULL};
	if(owner)__atomic_store_n(&owner->blk_plug,plug,__ATOMIC_RELEASE);
	spinlock_unlock(&blk_plug_owner_lock);
}

void blk_finish_plug(blk_plug*plug){
	blk_plug*parent;
	task*owner;
	bool linked=false;
	if(!plug)return;
	spinlock_lock(&blk_plug_owner_lock);
	parent=plug->parent;
	owner=plug->owner;
	if(owner&&__atomic_load_n(&owner->blk_plug,__ATOMIC_ACQUIRE)==plug&&
		(!parent||parent->owner==owner)){
		__atomic_store_n(&owner->blk_plug,parent,__ATOMIC_RELEASE);
		linked=true;
	}
	plug->owner=NULL,plug->parent=NULL;
	spinlock_unlock(&blk_plug_owner_lock);
	if(linked&&parent)blk_plug_splice(plug,parent);
	else blk_plug_flush(plug);
}

void blk_task_flush_plug(task*t){
	blk_plug*plug;
	bool exiting;
	if(!t)return;
	if(!__atomic_load_n(&t->blk_plug,__ATOMIC_ACQUIRE))return;
	exiting=t->state==TASK_ZOMBIE||t->state==TASK_DEAD;
	spinlock_lock(&blk_plug_owner_lock);
	plug=t->blk_plug;
	spinlock_unlock(&blk_plug_owner_lock);
	/* Flush queued requests at a scheduling or waited-I/O boundary while
	 * retaining the task's plug. The caller may append more requests later. */
	blk_plug_flush_chain(plug);
	if(exiting){
		spinlock_lock(&blk_plug_owner_lock);
		if(t->blk_plug==plug)__atomic_store_n(&t->blk_plug,NULL,__ATOMIC_RELEASE);
		while(plug){
			blk_plug*parent=plug->parent;
			if(plug->owner==t)plug->owner=NULL;
			plug->parent=NULL;
			plug=parent;
		}
		spinlock_unlock(&blk_plug_owner_lock);
	}
}

static void blk_stat_begin(bio*b){
	if(b->op==BIO_RESET)return;
	b->stat_start_tick=timer_read_tick();
	for(gendisk*disk=b->disk;disk;disk=disk->parent){
		uintn_t flags;
		if(disk->parent&&b->op==BIO_FLUSH)continue;
		flags=spinlock_lock_irqsave(&disk->stat_lock);
		blk_stat_timing_update_locked(disk);
		if(!disk->stat_io_depth++)disk->stat_queued_updated=b->stat_start_tick;
		if(b->op==BIO_READ)disk->stat_read_depth++;
		else if(b->op==BIO_WRITE||b->op==BIO_DISCARD||
			b->op==BIO_SECURE_ERASE)disk->stat_write_depth++;
		spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	}
	b->stat_active=true;
}

static void blk_stat_end(bio*b){
	uint64_t elapsed,sectors;
	if(!b->stat_active)return;
	b->stat_active=false;
	elapsed=timer_read_tick()-b->stat_start_tick;
	sectors=(b->op==BIO_READ||b->op==BIO_WRITE||
		b->op==BIO_DISCARD||b->op==BIO_SECURE_ERASE)?
		b->bytes/BLOCK_SECTOR_SIZE:0;
	for(gendisk*disk=b->disk;disk;disk=disk->parent){
		uintn_t flags;
		if(disk->parent&&b->op==BIO_FLUSH)continue;
		flags=spinlock_lock_irqsave(&disk->stat_lock);
		blk_stat_timing_update_locked(disk);
		blk_stat_add(blk_stat_cpu(disk),b->op,sectors,elapsed);
		disk->stat_io_depth--;
		switch(b->op){
		case BIO_READ:disk->stat_read_depth--;break;
		case BIO_WRITE:disk->stat_write_depth--;break;
		case BIO_DISCARD:case BIO_SECURE_ERASE:disk->stat_write_depth--;break;
		default:break;
		}
		spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	}
}

static void blk_finish_request(request*r,bool wake);

static bool blk_request_has_waiter(const request*r){
	for(bio*b=r?r->bios:NULL;b;b=b->bi_next)
		if(b->waiter)return true;
	return false;
}

#ifdef CONFIG_FULL_SELFTEST
static void(*blk_test_nested_wait_hook)(void);
static void(*blk_test_bio_endio_hook)(bio*,void*);
static void*blk_test_bio_endio_context;

void blk_test_set_nested_wait_hook(void(*hook)(void)){
	uintn_t flags=spinlock_lock_irqsave(&blk_test_hooks_lock);
	blk_test_nested_wait_hook=hook;
	spinlock_unlock_irqrestore(&blk_test_hooks_lock,flags);
}

void blk_test_set_bio_endio_hook(void(*hook)(bio*,void*),void*context){
	uintn_t flags=spinlock_lock_irqsave(&blk_test_hooks_lock);
	blk_test_bio_endio_context=context;
	blk_test_bio_endio_hook=hook;
	spinlock_unlock_irqrestore(&blk_test_hooks_lock,flags);
}
#endif

void bio_endio(bio*b,int status){
	if(unlikely(!b))return;
	if(b->request){
		request*r=b->request;
		request_queue*q=r->queue;
		gendisk*disk=r->bios?r->bios->disk:NULL;
		bool sync_context=blk_sched_enabled()&&sched_can_block();
		bool finish_sync=false,dispatching;
		if(disk)blk_disk_pin_io(disk);
		uintn_t flags=spinlock_lock_irqsave(&q->lock);
		if(r->state==BLK_REQUEST_IN_FLIGHT){
			r->status=status;
			r->state=BLK_REQUEST_COMPLETED;
			r->next=NULL;
			dispatching=r->dispatching;
			finish_sync=sync_context&&blk_request_has_waiter(r)&&
				!r->post_flush&&!dispatching;
			if(!finish_sync&&!dispatching){
				if(q->completed_tail)q->completed_tail->next=r;
				else q->completed_head=r;
				q->completed_tail=r;
			}
			spinlock_unlock_irqrestore(&q->lock,flags);
			if(finish_sync){
				blk_finish_request(r,true);
				if(disk)blk_disk_unpin_io(disk);
				return;
			}
			if(blk_sched_enabled()&&!dispatching){
				blk_queue_wake_notify(q,true);
				blk_queue_complete(q);
			}
			if(disk)blk_disk_unpin_io(disk);
			return;
		}
		spinlock_unlock_irqrestore(&q->lock,flags);
		if(disk)blk_disk_unpin_io(disk);
		return;
	}
	blk_stat_end(b);
	b->status=status;
	completion*waiter=b->waiter;
	int*wait_status=b->wait_status;
	b->waiter=NULL,b->wait_status=NULL;
	if(wait_status)*wait_status=status;
	if(b->end_io)b->end_io(b);
#ifdef CONFIG_FULL_SELFTEST
	void(*hook)(bio*,void*);
	void*context;
	uintn_t hook_flags=spinlock_lock_irqsave(&blk_test_hooks_lock);
	hook=blk_test_bio_endio_hook;
	context=blk_test_bio_endio_context;
	spinlock_unlock_irqrestore(&blk_test_hooks_lock,hook_flags);
	if(unlikely(hook))hook(b,context);
#endif
	complete(&b->done);
	if(waiter)complete(waiter);
}

static int bio_validate(bio*b){
	bio_crypt_ctx last;
	size_t i,total=0;
	uint64_t sectors,start;
	unsigned block;
	int r;
	if(unlikely(!b||!b->disk||!b->disk->queue||!b->disk->ops))RET(EINVAL);
	if(unlikely(b->disk->queue->limits.virt_boundary||
		b->disk->queue->limits.dma_alignment))RET(ENOTSUP);
	if(unlikely(b->op!=BIO_READ&&b->op!=BIO_WRITE&&b->op!=BIO_FLUSH&&
		b->op!=BIO_RESET&&b->op!=BIO_DISCARD&&b->op!=BIO_SECURE_ERASE))RET(EINVAL);
	if(unlikely(b->opf&~REQ_VALID_MASK))RET(EINVAL);
	if(unlikely(b->op!=BIO_WRITE&&(b->opf&(REQ_PREFLUSH|REQ_FUA))))RET(EINVAL);
	if(unlikely(b->op!=BIO_READ&&(b->opf&REQ_RAHEAD)))RET(EINVAL);
	if(unlikely((b->op==BIO_FLUSH||b->op==BIO_RESET)&&
		(b->opf&~REQ_SYNC)))RET(EINVAL);
	if(unlikely(b->extended_verify&&b->op!=BIO_RESET))RET(EINVAL);
	if(unlikely(b->crypt_flags&~(BIO_CRYPT_SKIP_DEFAULT_KEY|BIO_CRYPT_DEFAULT_KEY_CONSUMED|
		BIO_CRYPT_RAW_VIEW)))RET(EINVAL);
	if(unlikely((b->crypt_flags&BIO_CRYPT_RAW_VIEW)&&
		(b->crypt_ctx||b->crypt_flags&(BIO_CRYPT_SKIP_DEFAULT_KEY|BIO_CRYPT_DEFAULT_KEY_CONSUMED))))
		RET(EINVAL);
	if(unlikely((b->crypt_flags&BIO_CRYPT_SKIP_DEFAULT_KEY)&&
		(!bio_crypt_fscrypt_inode(b)||(b->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED))))RET(EINVAL);
	if(unlikely(!!(b->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED)!=!!b->crypt_default_key_owner))RET(EINVAL);
	for(gendisk*d=b->disk;d;d=d->parent)
		if(d->readonly_policy&&(r=blk_readonly_check(d->readonly_policy,b->op)))return r;
	if(unlikely(b->op==BIO_WRITE&&blk_disk_read_only(b->disk)))RET(EROFS);
	if(b->op==BIO_READ||b->op==BIO_WRITE){
		if(!blk_disk_media_present(b->disk))RET(ENOMEDIUM);
	}
	if(b->op==BIO_FLUSH||b->op==BIO_RESET){
		if(unlikely(b->vec_count||b->bytes||b->crypt_ctx||b->crypt_keyslot||b->crypt_flags))
			RET(EINVAL);
		return fence_check(b,0);
	}
	if(b->op==BIO_DISCARD||b->op==BIO_SECURE_ERASE){
		uint64_t maximum=b->op==BIO_DISCARD?b->disk->max_discard_sectors:
			b->disk->max_secure_erase_sectors;
		unsigned granularity=b->op==BIO_DISCARD?b->disk->discard_granularity:
			b->disk->secure_erase_granularity;
		if(unlikely(b->vec_count||b->crypt_ctx||b->crypt_keyslot||!b->bytes))RET(EINVAL);
		if(blk_disk_read_only(b->disk)&&!b->disk->erase_read_only)RET(EROFS);
		if(unlikely(!maximum||!blk_disk_media_present(b->disk)))RET(ENOTSUP);
		if(unlikely(b->bytes%BLOCK_SECTOR_SIZE))RET(EINVAL);
		sectors=b->bytes/BLOCK_SECTOR_SIZE;
		if(unlikely(b->sector>b->disk->capacity||sectors>b->disk->capacity-b->sector))RET(EIO);
		granularity=granularity?:b->disk->logical_block_size;
		if(unlikely(!granularity||granularity%BLOCK_SECTOR_SIZE))RET(EINVAL);
		if(unlikely(b->disk->start_sector>UINT64_MAX-b->sector))RET(EOVERFLOW);
		start=b->disk->start_sector+b->sector;
		if(start>UINT64_MAX/BLOCK_SECTOR_SIZE)RET(EOVERFLOW);
		start*=BLOCK_SECTOR_SIZE;
		if(unlikely(start%granularity||b->bytes%granularity))RET(EINVAL);
		if(unlikely(blk_write_protected_range_owner(
			b->disk,b->sector,sectors,b->holder)))return EBUSY;
		return 0;
	}
	if(unlikely(!b->vecs||!b->vec_count))RET(EINVAL);
	for(i=0;i<b->vec_count;i++){
		bio_vec*vec=&b->vecs[i];
		if(unlikely((!vec->data&&!vec->page)||!vec->len))RET(EINVAL);
		if(vec->page&&unlikely(vec->offset>=PAGE_SIZE||vec->len>PAGE_SIZE-vec->offset))RET(EINVAL);
		if(b->disk->queue->limits.max_segment_size&&
			vec->len>b->disk->queue->limits.max_segment_size)RET(E2BIG);
		if(unlikely(total>SIZE_MAX-b->vecs[i].len))RET(EOVERFLOW);
		total+=b->vecs[i].len;
	}
	if(b->bytes&&unlikely(b->bytes!=total))RET(EINVAL);
	b->bytes=total;
	block=b->disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(unlikely(block<BLOCK_SECTOR_SIZE||block%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(unlikely(total%block))RET(EINVAL);
	sectors=total/BLOCK_SECTOR_SIZE;
	if(b->disk->queue->limits.max_segments&&
		b->vec_count>b->disk->queue->limits.max_segments)RET(E2BIG);
	if(b->disk->queue->limits.max_sectors&&
		sectors>b->disk->queue->limits.max_sectors)RET(E2BIG);
	if(unlikely(b->sector>b->disk->capacity||sectors>b->disk->capacity-b->sector))RET(EIO);
	if(b->op==BIO_WRITE){
		blk_readonly_policy*policy=NULL;
		for(gendisk*d=b->disk;d;d=d->parent)if(d->readonly_policy){
			policy=d->readonly_policy;
			break;
		}
		if(policy&&!blk_readonly_window_contains(policy,b->disk,b->sector,sectors))RET(EROFS);
	}
	if(unlikely((r=fence_check(b,sectors))))return r;
	if(unlikely(b->op==BIO_WRITE&&write_protected_range_owner(
		b->disk,b->sector,sectors,b->holder,
		b->raw_write_unprotected&&b->holder)))return EBUSY;
	if(b->crypt_ctx){
		const blk_crypto_key*key=b->crypt_ctx->bc_key;
		bool supported;
		unsigned unit;
		if(unlikely(!key))RET(EINVAL);
		supported=b->crypt_ctx->software||b->disk->queue->crypto_passthrough||
			blk_crypto_config_supported(b->disk->queue->crypto_profile,&key->crypto_cfg);
		if(unlikely(!supported))RET(ENOTSUP);
		unit=key->crypto_cfg.data_unit_size;
		if(unlikely(!unit||total%unit))RET(EINVAL);
		last=*b->crypt_ctx;
		if(unlikely((r=bio_crypt_ctx_advance(&last,total-unit))!=0))return r;
	}else if(unlikely(b->crypt_keyslot))RET(EINVAL);
	return 0;
}

static int blk_flush_disk(gendisk*d){
	if(unlikely(!d))RET(EINVAL);
	if(d->ops&&d->ops->flush)return d->ops->flush(d);
	/* A write-through device without a flush callback has nothing to flush. */
	if(!d->write_caching)return 0;
	return ENOTSUP;
}

static void blk_finish_request(request*r,bool wake){
	request_queue*q=r->queue;
	gendisk*d=r->bios?r->bios->disk:NULL;
	int status;
	bool runnable;
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	if(r->state!=BLK_REQUEST_COMPLETED){
		spinlock_unlock_irqrestore(&q->lock,flags);
		return;
	}
	if(r->post_flush&&!r->status){
		r->state=BLK_REQUEST_POSTFLUSH;
		spinlock_unlock_irqrestore(&q->lock,flags);
		status=blk_flush_disk(d);
		flags=spinlock_lock_irqsave(&q->lock);
		if(r->state!=BLK_REQUEST_POSTFLUSH){
			spinlock_unlock_irqrestore(&q->lock,flags);
			return;
		}
		r->status=status;
	}
	status=r->status;
	r->state=BLK_REQUEST_FINISHED;
	if(q->in_flight)q->in_flight--;
	if(r->barrier)q->barrier_active=false;
	runnable=q->completed_head||(q->head&&!q->barrier_active&&
		q->in_flight<MAX(q->queue_depth,1U));
	spinlock_unlock_irqrestore(&q->lock,flags);
	blk_stat_end(&r->dispatch);
	if(d){
		uintn_t lifetime_flags=spinlock_lock_irqsave(&d->lifetime_lock);
		if(r->op==BIO_READ){
			d->read_ops++;
			d->read_bytes+=r->bytes;
		}else if(r->op==BIO_WRITE){
			d->write_ops++;
			d->write_bytes+=r->bytes;
		}
		if(status)d->errors++;
		spinlock_unlock_irqrestore(&d->lifetime_lock,lifetime_flags);
	}
	if(r->crypt_keyslot)blk_crypto_put_keyslot(r->crypt_keyslot);
	if(wake&&runnable&&blk_sched_enabled())blk_queue_progress(q);
	bio*b=r->bios,*next;
	while(b){
		bio_end_io_t end_io=b->end_io;
		completion*waiter=b->waiter;
		int*wait_status=b->wait_status;
		gendisk*disk=b->disk;
		next=b->bi_next;
		b->bi_next=NULL,b->status=status;
		b->waiter=NULL,b->wait_status=NULL;
		if(wait_status)*wait_status=status;
		if((b->op==BIO_WRITE&&!b->buffer_write)||b->op==BIO_DISCARD||b->op==BIO_SECURE_ERASE)
			bdev_written(b);
		if(end_io)end_io(b);
#ifdef CONFIG_FULL_SELFTEST
		void(*hook)(bio*,void*);
		void*context;
		uintn_t hook_flags=spinlock_lock_irqsave(&blk_test_hooks_lock);
		hook=blk_test_finish_bio_hook;
		context=blk_test_finish_bio_context;
		spinlock_unlock_irqrestore(&blk_test_hooks_lock,hook_flags);
		if(unlikely(hook))hook(b,context);
#endif
		blk_bio_exit(disk);
		complete(&b->done);
		if(waiter)complete(waiter);
		b=next;
	}
	free(r->vecs);
	free(r);
}

static request*blk_take_completed(request_queue*q){
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	request*r=q->completed_head;
	if(r){
		q->completed_head=r->next;
		if(!q->completed_head)q->completed_tail=NULL;
		r->next=NULL;
	}
	spinlock_unlock_irqrestore(&q->lock,flags);
	return r;
}

static void blk_complete_workfn(work_struct*work){
	request_queue*q=container_of_work(work,request_queue,complete_work);
	request*r;
	while((r=blk_take_completed(q))!=NULL)
		blk_finish_request(r,true);
}

static void blk_dispatch_request(request*r){
	bio*source=r->bios;
	bio*b=&r->dispatch;
	uint64_t stat_start_tick=b->stat_start_tick;
	bool stat_active=b->stat_active;
	unsigned opf=r->opf&~REQ_PREFLUSH;
	int status=0;
	if(unlikely(!source)){
		bio_endio(b,EINVAL);
		return;
	}
	*b=(bio){
		.disk=source->disk,.sector=r->sector,.op=r->op,
		.opf=r->post_flush?opf&~REQ_FUA:opf,
		.vecs=r->vecs?:source->vecs,.vec_count=r->vec_count,.bytes=r->bytes,
		.holder=source->holder,.raw_write_unprotected=source->raw_write_unprotected,
		.crypt_ctx=r->crypt_ctx,.crypt_flags=source->crypt_flags,
		.crypt_default_key_owner=source->crypt_default_key_owner,
		.extended_verify=r->extended_verify,.request=r,
		.stat_start_tick=stat_start_tick,.stat_active=stat_active,
	};
	uintn_t dispatch_flags=spinlock_lock_irqsave(&r->queue->lock);
	r->dispatching=true;
	spinlock_unlock_irqrestore(&r->queue->lock,dispatch_flags);
	r->start_time=timer_read_tick();
	if(r->crypt_ctx&&!b->disk->queue->crypto_passthrough){
		status=blk_crypto_get_keyslot(
			b->disk->queue->crypto_profile,
			r->crypt_ctx->bc_key,&r->crypt_keyslot
		);
		b->crypt_keyslot=r->crypt_keyslot;
	}
	if(!status&&b->disk->start_sector>UINT64_MAX-b->sector)status=EOVERFLOW;
	else if(!status){
		b->sector+=b->disk->start_sector;
		if(b->op==BIO_FLUSH)
			status=blk_flush_disk(b->disk);
		else if(b->op==BIO_RESET)
			status=b->disk->ops->reset?
				b->disk->ops->reset(b->disk,b->extended_verify):ENOTSUP;
		else{
			if(b->op==BIO_WRITE&&(r->opf&REQ_PREFLUSH))
				status=blk_flush_disk(b->disk);
			if(!status)status=b->disk->ops->submit?
				b->disk->ops->submit(b->disk,b):ENOTSUP;
		}
	}
	{
		const uint32_t internal_crypt_flags=
			BIO_CRYPT_SKIP_DEFAULT_KEY|BIO_CRYPT_DEFAULT_KEY_CONSUMED;
		for(bio*original=r->bios;original;original=original->bi_next){
			original->crypt_flags=(original->crypt_flags&~internal_crypt_flags)|
				(b->crypt_flags&internal_crypt_flags);
			original->crypt_default_key_owner=b->crypt_default_key_owner;
		}
	}
	if(r->op==BIO_FLUSH||r->op==BIO_RESET||status)bio_endio(b,status);
	dispatch_flags=spinlock_lock_irqsave(&r->queue->lock);
	r->dispatching=false;
	if(r->state==BLK_REQUEST_COMPLETED){
		r->next=NULL;
		if(r->queue->completed_tail)
			r->queue->completed_tail->next=r;
		else r->queue->completed_head=r;
		r->queue->completed_tail=r;
	}
	spinlock_unlock_irqrestore(&r->queue->lock,dispatch_flags);
}

static void blk_run_queue(request_queue*q){
	task*t=task_current();
	uintn_t flags=spinlock_lock_irqsave(&q->lock);
	if(q->dispatch_active){
		spinlock_unlock_irqrestore(&q->lock,flags);
		return;
	}
	q->dispatch_active=true;
	spinlock_unlock_irqrestore(&q->lock,flags);
	if(t)t->blk_dispatch_depth++;
	for(;;){
		request*r=blk_take_completed(q);
		if(r){
			blk_finish_request(r,false);
			continue;
		}
		flags=spinlock_lock_irqsave(&q->lock);
		if(q->head&&!q->barrier_active&&
			q->in_flight<MAX(q->queue_depth,1U)){
			r=blk_queue_pick_locked(q);
			if(r){
				r->state=BLK_REQUEST_IN_FLIGHT;
				q->in_flight++;
				if(r->barrier)q->barrier_active=true;
			}
		}
		if(!r){
			q->dispatch_active=false;
			spinlock_unlock_irqrestore(&q->lock,flags);
			break;
		}
		spinlock_unlock_irqrestore(&q->lock,flags);
		blk_dispatch_request(r);
	}
	if(t)t->blk_dispatch_depth--;
}

static void blk_queue_work(work_struct*work){
	request_queue*q=container_of_work(work,request_queue,work);
	blk_run_queue(q);
}

static void blk_progress_workfn(work_struct*work){
	request_queue*q=container_of_work(work,request_queue,progress_work);
	blk_run_queue(q);
}

int blk_disk_enter_tree(gendisk*disk){
	int r;
	if(unlikely(!disk))RET(EINVAL);
	if(disk->parent&&(r=blk_disk_enter_tree(disk->parent)))return r;
	if(!(r=blk_disk_enter_io(disk)))return 0;
	for(gendisk*parent=disk->parent;parent;parent=parent->parent)
		blk_disk_exit_io(parent);
	return r;
}

void blk_disk_exit_tree(gendisk*disk){
	for(;disk;disk=disk->parent)blk_disk_exit_io(disk);
}

static int blk_bio_enter(gendisk*disk){
	return blk_disk_enter_tree(disk);
}

static void blk_bio_exit(gendisk*disk){
	blk_disk_exit_tree(disk);
}

/* File DUNs have reached the leaf queue. Preserve the original vectors
 * until every unit succeeds and never forward a transient key to ICE. */
static int software_bio(bio*b){
	bio_crypt_ctx ctx=*b->crypt_ctx;
	const blk_crypto_key*key=ctx.bc_key;
	unsigned unit=key->crypto_cfg.data_unit_size;
	if(key->crypto_cfg.key_type!=BLK_CRYPTO_KEY_TYPE_RAW||
		key->crypto_cfg.crypto_mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||
		key->size!=64||b->crypt_keyslot)return ENOTSUP;
	uint8_t*buf=malloc(b->bytes);
	if(!buf)return ENOMEM;
	bio_vec vec={.data=buf,.len=b->bytes};
	bio child={.disk=b->disk,.op=b->op,.sector=b->sector,.holder=b->holder,
		.opf=b->opf,.raw_write_unprotected=b->raw_write_unprotected,
		.vecs=&vec,.vec_count=1,.bytes=b->bytes};
	int r=0;
	if(b->op==BIO_READ)r=submit_bio_wait(&child);
	else for(size_t i=0,off=0;i<b->vec_count;off+=b->vecs[i++].len)
		memcpy(buf+off,bio_vec_data(&b->vecs[i]),b->vecs[i].len);
	for(size_t off=0;!r&&off<b->bytes;off+=unit){
		uint8_t iv[16];
		for(unsigned i=0;i<sizeof(iv);i++)iv[i]=ctx.bc_dun[i/8]>>(8*(i%8));
		crypto_request request={.algorithm=CRYPTO_ALGORITHM_AES_XTS,.encrypt=b->op==BIO_WRITE,
			.key=key->bytes,.key_length=key->size,.iv=iv,.iv_length=sizeof(iv),
			.src=buf+off,.dst=buf+off,.length=unit};
		r=crypto_submit_provider("software-aes",&request);
		if(!r&&off+unit<b->bytes)r=bio_crypt_ctx_advance(&ctx,unit);
	}
	if(!r&&b->op==BIO_WRITE)r=submit_bio_wait(&child);
	if(!r&&b->op==BIO_READ)
		for(size_t i=0,off=0;i<b->vec_count;off+=b->vecs[i++].len)
			memcpy(bio_vec_data(&b->vecs[i]),buf+off,b->vecs[i].len);
	crypto_memzero(buf,b->bytes);
	free(buf);
	return r;
}

int submit_bio(bio*b){
	int r;
	request*req;
	request_queue*q;
	task*t;
	unsigned opf;
	bool post_flush=false,barrier;
	if(unlikely(!b||!b->disk))RET(EINVAL);
	if(blk_sched_enabled()&&!sched_can_block())RET(EWOULDBLOCK);
	might_sleep();
	if(unlikely((r=blk_disk_enter_tree(b->disk))!=0))return r;
	if(unlikely((r=bio_validate(b))!=0))goto done;
	q=b->disk->queue;
	completion_init(&b->done,"bio");
	b->status=EINPROGRESS;
	b->bi_next=NULL;
	if(blk_sched_enabled())blk_dispatch_ensure();
	if(b->crypt_ctx&&b->crypt_ctx->software&&!q->crypto_passthrough){
		r=software_bio(b);
		blk_bio_exit(b->disk);
		bio_endio(b,r);
		return 0;
	}
	if(unlikely(!(req=zalloc(sizeof(*req))))){
		r=ENOMEM;
		goto done;
	}
	opf=b->opf;
	if(b->op==BIO_WRITE&&!b->disk->write_caching)
		opf&=~(REQ_PREFLUSH|REQ_FUA);
	if(b->op==BIO_WRITE&&b->disk->write_caching){
		post_flush=!!(opf&REQ_FUA)&&!q->limits.fua_supported;
	}
	barrier=b->op==BIO_FLUSH||b->op==BIO_RESET||
		(b->op==BIO_WRITE&&b->disk->write_caching&&
		 (opf&(REQ_PREFLUSH|REQ_FUA)));
	*req=(request){
		.bios=b,.bio_tail=b,.queue=q,.sector=b->sector,.bytes=b->bytes,
		.vec_count=b->vec_count,.op=b->op,.opf=opf,.post_flush=post_flush,
		.crypt_ctx=b->crypt_ctx,
		.extended_verify=b->extended_verify,.state=BLK_REQUEST_QUEUED,
		.barrier=barrier,
	};
	t=task_current();
	blk_plug*plug=t?__atomic_load_n(&t->blk_plug,__ATOMIC_ACQUIRE):NULL;
	if(plug&&!b->waiter){
		if((req->op==BIO_READ||req->op==BIO_WRITE)&&
			!(req->opf&(REQ_PREFLUSH|REQ_FUA|REQ_NOMERGE))&&
			!req->crypt_ctx&&b->vec_count){
			size_t capacity=q->limits.max_segments?
				q->limits.max_segments:b->vec_count+8U;
			if(capacity>=b->vec_count&&
				capacity<=SIZE_MAX/sizeof(*req->vecs)){
				req->vecs=malloc(capacity*sizeof(*req->vecs));
				if(req->vecs){
					memcpy(req->vecs,b->vecs,b->vec_count*sizeof(*req->vecs));
					req->vec_capacity=capacity;
				}
			}
		}
		if(plug!=__atomic_load_n(&t->blk_plug,__ATOMIC_ACQUIRE))
			blk_enqueue_request(req);
		else if(plug->count>=BLK_PLUG_MAX_REQUESTS){
			blk_plug_flush_chain(plug);
			blk_enqueue_request(req);
		}else blk_plug_add(plug,req);
	}else{
		/* A waited BIO must not overtake work already in the task plug. */
		if(t&&__atomic_load_n(&t->blk_plug,__ATOMIC_ACQUIRE))
			blk_task_flush_plug(t);
		blk_enqueue_request(req);
	}
	return 0;
done:
	blk_disk_exit_tree(b->disk);
	return r;
}

int submit_bio_wait(bio*b){
	completion done;
	request_queue*q=NULL;
	gendisk*disk;
	bool pinned=false;
	int status=EINPROGRESS,r;
	task*t=task_current();
	if(unlikely(!b||!b->disk))RET(EINVAL);
	disk=b->disk;
	if(t&&t->blk_dispatch_depth){
		if((r=blk_bio_enter(disk))!=0)return r;
		pinned=true;
	}
	completion_init(&done,"bio-wait");
	b->waiter=&done,b->wait_status=&status;
	if((r=submit_bio(b))!=0){
		b->waiter=NULL,b->wait_status=NULL;
		if(pinned)blk_bio_exit(disk);
		return r;
	}
	if(pinned){
#ifdef CONFIG_FULL_SELFTEST
		void(*hook)(void);
		uintn_t hook_flags=spinlock_lock_irqsave(&blk_test_hooks_lock);
		hook=blk_test_nested_wait_hook;
		spinlock_unlock_irqrestore(&blk_test_hooks_lock,hook_flags);
		if(hook)hook();
#endif
		q=disk->queue;
		if(q)blk_queue_work(&q->work);
		blk_bio_exit(disk);
	}
	blk_wait_for_completion(&done);
	return status;
}

int blk_disk_stats_publish(gendisk*disk){
	int r;
	blk_cpu_stats*stats;
	uintn_t flags;
	if(unlikely(!disk))RET(EINVAL);
	if(unlikely(disk->stats_attr||disk->inflight_attr||disk->scheduler_attr))RET(EEXIST);
	stats=zalloc(sizeof(*stats)*CPU_MAX_COUNT);
	if(!stats)RET(ENOMEM);
	disk->stats_attr=zalloc(sizeof(*disk->stats_attr));
	disk->inflight_attr=zalloc(sizeof(*disk->inflight_attr));
	if(!disk->parent)disk->scheduler_attr=zalloc(sizeof(*disk->scheduler_attr));
	if(!disk->stats_attr||!disk->inflight_attr||
		(!disk->parent&&!disk->scheduler_attr)){
		free(disk->scheduler_attr),free(disk->stats_attr);
		free(disk->inflight_attr),free(stats);
		disk->scheduler_attr=NULL,disk->stats_attr=NULL,disk->inflight_attr=NULL;
		return ENOMEM;
	}
	flags=spinlock_lock_irqsave(&disk->stat_lock);
	disk->cpu_stats=stats;
	spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	if(disk->parent)snprintf(disk->stats_path,sizeof(disk->stats_path),
		"/block/%s/%s/stat",disk->parent->name,disk->name);
	else snprintf(disk->stats_path,sizeof(disk->stats_path),"/block/%s/stat",disk->name);
	*disk->stats_attr=(sysfs_attribute){.path=disk->stats_path,.mode=0444,.context=disk,
		.read=blk_stat_read,.get_size=blk_stat_get_size};
	if(disk->parent)snprintf(disk->inflight_path,sizeof(disk->inflight_path),
		"/block/%s/%s/inflight",disk->parent->name,disk->name);
	else snprintf(disk->inflight_path,sizeof(disk->inflight_path),"/block/%s/inflight",disk->name);
	*disk->inflight_attr=(sysfs_attribute){.path=disk->inflight_path,.mode=0444,.context=disk,
		.read=blk_inflight_read,.get_size=blk_inflight_get_size};
	if(disk->scheduler_attr){
		snprintf(disk->scheduler_path,sizeof(disk->scheduler_path),
			"/block/%s/queue/scheduler",disk->name);
		*disk->scheduler_attr=(sysfs_attribute){
			.path=disk->scheduler_path,.mode=0644,.context=disk,
			.read=blk_scheduler_read,.get_size=blk_scheduler_get_size,
			.write=blk_scheduler_write,
		};
	}
	if((r=sysfs_register_attribute(disk->stats_attr))!=0)goto fail;
	if((r=sysfs_register_attribute(disk->inflight_attr))!=0){
		(void)sysfs_unregister_attribute(disk->stats_attr);
		goto fail;
	}
	if(disk->scheduler_attr){
		r=sysfs_register_attribute(disk->scheduler_attr);
		if(r)goto fail;
	}
	return 0;
fail:
	blk_disk_stats_unpublish(disk);
	return r;
}

void blk_disk_stats_unpublish(gendisk*disk){
	blk_cpu_stats*stats;
	uintn_t flags;
	if(!disk)return;
	if(disk->scheduler_attr)(void)sysfs_unregister_attribute(disk->scheduler_attr);
	if(disk->inflight_attr)(void)sysfs_unregister_attribute(disk->inflight_attr);
	if(disk->stats_attr)(void)sysfs_unregister_attribute(disk->stats_attr);
	flags=spinlock_lock_irqsave(&disk->stat_lock);
	stats=disk->cpu_stats;
	disk->cpu_stats=NULL;
	spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	free(disk->scheduler_attr),free(disk->inflight_attr);
	free(disk->stats_attr),free(stats);
	disk->scheduler_attr=NULL,disk->inflight_attr=NULL,disk->stats_attr=NULL;
}

static int blk_rw(
	gendisk*d,sector_t sector,void*data,size_t bytes,bio_op op,
	void*holder,unsigned opf,bool unprotected
){
	request_queue*q=d?d->queue:NULL;
	size_t done=0;
	unsigned block=d?(d->logical_block_size?:BLOCK_SECTOR_SIZE):BLOCK_SECTOR_SIZE;
	if(unlikely(!d||!data||!bytes||!block||bytes%block))RET(EINVAL);
	if(unlikely(!q))RET(ENODEV);
	while(done<bytes){
		bio_vec*vecs=NULL;
		size_t limit=bytes-done,chunk=0,max_segment;
		size_t capacity;
		unsigned count=0;
		if(q->limits.max_sectors){
			uint64_t max=(uint64_t)q->limits.max_sectors*BLOCK_SECTOR_SIZE;
			if(max<limit)limit=(size_t)max;
		}
		max_segment=q->limits.max_segment_size?:SIZE_MAX;
		if(q->limits.max_segments&&max_segment!=SIZE_MAX&&
			max_segment<=SIZE_MAX/q->limits.max_segments){
			size_t max=(size_t)q->limits.max_segments*max_segment;
			if(max<limit)limit=max;
		}
		limit=round_down(limit,block);
		if(unlikely(!limit))RET(E2BIG);
		if(!q->limits.max_segments&&!q->limits.max_segment_size){
			vecs=malloc(sizeof(*vecs));
			if(!vecs)RET(ENOMEM);
			vecs[0]=(bio_vec){.data=(uint8_t*)data+done,.len=limit};
			count=1,chunk=limit;
		}else{
			capacity=q->limits.max_segments?:limit/PAGE_SIZE+2U;
			if(unlikely(capacity>SIZE_MAX/sizeof(*vecs)))RET(EOVERFLOW);
			vecs=malloc(capacity*sizeof(*vecs));
			if(!vecs)RET(ENOMEM);
			while(chunk<limit&&count<capacity){
				uint8_t*address=(uint8_t*)data+done+chunk;
				page*p=virt_to_page(address);
				size_t part=limit-chunk,offset=0;
				if(p){
					offset=(uintptr_t)address&(PAGE_SIZE-1U);
					part=MIN(part,PAGE_SIZE-offset);
				}
				part=MIN(part,max_segment);
				if(unlikely(!part))break;
				vecs[count++]=(bio_vec){
					.data=p?NULL:address,.len=part,.page=p,.offset=offset,
				};
				chunk+=part;
			}
			if(chunk%block){
				size_t trim=chunk%block;
				if(unlikely(!count||vecs[count-1].len<=trim)){
					free(vecs);
					RET(E2BIG);
				}
				vecs[count-1].len-=trim,chunk-=trim;
			}
		}
		bio b={
			.disk=d,.sector=sector+done/BLOCK_SECTOR_SIZE,.op=op,
			.opf=opf,.vecs=vecs,.vec_count=count,.bytes=chunk,.holder=holder,
			.raw_write_unprotected=unprotected,
		};
		int r=submit_bio_wait(&b);
		free(vecs);
		if(r)return r;
		done+=chunk;
	}
	return 0;
}

int blk_read(gendisk*d,sector_t sector,void*data,size_t bytes){
	return blk_read_flags(d,sector,data,bytes,REQ_SYNC);
}

int blk_read_flags(gendisk*d,sector_t sector,void*data,size_t bytes,unsigned opf){
	return blk_rw(d,sector,data,bytes,BIO_READ,NULL,opf,false);
}
int blk_write(gendisk*d,sector_t sector,const void*data,size_t bytes){
	return blk_write_flags(d,sector,data,bytes,REQ_SYNC);
}

int blk_write_flags(gendisk*d,sector_t sector,const void*data,size_t bytes,unsigned opf){
	return blk_write_owner_flags(d,sector,data,bytes,opf,NULL);
}

int blk_write_owner(gendisk*d,sector_t sector,const void*data,size_t bytes,void*holder){
	return blk_write_owner_flags(d,sector,data,bytes,REQ_SYNC,holder);
}

int blk_write_owner_flags(
	gendisk*d,sector_t sector,const void*data,size_t bytes,
	unsigned opf,void*holder
){
	return blk_rw(d,sector,(void*)data,bytes,BIO_WRITE,holder,opf,false);
}

int blk_write_owner_unprotected(
	gendisk*d,sector_t sector,const void*data,size_t bytes,void*holder,
	bool unprotected
){
	return blk_rw(d,sector,(void*)data,bytes,BIO_WRITE,holder,REQ_SYNC,unprotected);
}

int blk_discard(gendisk*d,sector_t sector,size_t bytes,bool secure){
	unsigned char token;
	bio b={
		.disk=d,
		.sector=sector,
		.op=secure?BIO_SECURE_ERASE:BIO_DISCARD,
		.bytes=bytes,
		.holder=&token,
	};
	int r;
	if(unlikely(!d||!bytes))RET(EINVAL);
	if((r=blk_raw_erase_begin(d,&token))!=0)return r;
	r=submit_bio_wait(&b);
	blk_raw_write_end(d,&token);
	return r;
}

static int blk_rw_raw(gendisk*d,sector_t sector,void*data,size_t bytes,bio_op op){
	bio_vec vec={.data=data,.len=bytes};
	bio b={.disk=d,.sector=sector,.op=op,.vecs=&vec,.vec_count=1,.bytes=bytes,
		.crypt_flags=BIO_CRYPT_RAW_VIEW};
	return submit_bio_wait(&b);
}

int blk_read_raw(gendisk*d,sector_t sector,void*data,size_t bytes){
	return blk_rw_raw(d,sector,data,bytes,BIO_READ);
}

int blk_write_raw(gendisk*d,sector_t sector,const void*data,size_t bytes,void*holder){
	bio_vec vec={.data=(void*)data,.len=bytes};
	bio b={.disk=d,.sector=sector,.op=BIO_WRITE,.vecs=&vec,.vec_count=1,.bytes=bytes,
		.holder=holder,.crypt_flags=BIO_CRYPT_RAW_VIEW};
	return submit_bio_wait(&b);
}

int blk_flush(gendisk*d){
	bio b={
		.disk=d,.opf=REQ_SYNC,
		.op=BIO_FLUSH,
	};
	return submit_bio_wait(&b);
}

bool blk_flush_supported(gendisk*d){
	if(!d||!d->ops)return false;
	if(d->ops->flush_supported)return d->ops->flush_supported(d);
	if(!d->write_caching)return true;
	return d->ops->flush!=NULL;
}

int blk_reset(gendisk*d,bool extended_verify){
	bio b={
		.disk=d,.opf=REQ_SYNC,
		.op=BIO_RESET,
		.extended_verify=extended_verify,
	};
	return submit_bio_wait(&b);
}

static int blk_claim_locked(gendisk*d,void*holder){
	if(d->rescan_active||d->partition_editor||d->shared_claim_count)return EBUSY;
	for(blk_range_claim*claim=d->range_claims;claim;claim=claim->next)
		if(claim->holder!=holder||claim->shared)return EBUSY;
	if(!d->claim_holder)d->claim_holder=holder,d->claim_count=1;
	else if(d->claim_holder==holder)d->claim_count++;
	else return EBUSY;
	return 0;
}

int blk_claim(gendisk*d,void*holder){
	int r;
	if(unlikely(!(d=whole_disk(d))||!holder))RET(EINVAL);
	spinlock_lock(&d->claim_lock);
	r=blk_claim_locked(d,holder);
	spinlock_unlock(&d->claim_lock);
	return r;
}

int blk_partition_edit_claim(gendisk*d,file*owner,bool acquire){
	int r=0;
	if(!d||!owner)return EINVAL;
	spinlock_lock(&d->claim_lock);
	if(acquire){
		r=d->claim_holder?EBUSY:blk_claim_locked(d,owner);
		if(!r)d->partition_editor=owner;
	}else if(d->partition_editor==owner){
		if(d->rescan_active||d->raw_owner)r=EBUSY;
		else d->partition_editor=NULL,d->claim_holder=NULL,d->claim_count=0;
	}
	spinlock_unlock(&d->claim_lock);
	return r;
}

void blk_release(gendisk*d,void*holder){
	if(unlikely(!(d=whole_disk(d))||!holder))return;
	spinlock_lock(&d->claim_lock);
	if(d->claim_holder==holder&&d->claim_count&&!--d->claim_count)
		d->claim_holder=NULL;
	spinlock_unlock(&d->claim_lock);
}

int blk_claim_shared(gendisk*d){
	int r=0;
	if(unlikely(!(d=whole_disk(d))))RET(EINVAL);
	spinlock_lock(&d->claim_lock);
	if(d->rescan_active||d->claim_holder)r=EBUSY;
	else for(blk_range_claim*claim=d->range_claims;claim;claim=claim->next)
		if(!claim->shared){r=EBUSY;break;}
	if(!r){
		if(unlikely(d->shared_claim_count==UINT_MAX))r=EOVERFLOW;
		else d->shared_claim_count++;
	}
	spinlock_unlock(&d->claim_lock);
	return r;
}

void blk_release_shared(gendisk*d){
	if(unlikely(!(d=whole_disk(d))))return;
	spinlock_lock(&d->claim_lock);
	WARN_ON(!d->shared_claim_count);
	if(d->shared_claim_count)d->shared_claim_count--;
	spinlock_unlock(&d->claim_lock);
}

bool blk_claimed(gendisk*d){
	bool claimed;
	if(unlikely(!(d=whole_disk(d))))return false;
	spinlock_lock(&d->claim_lock);
	claimed=d->claim_holder!=NULL||d->shared_claim_count!=0||d->range_claims!=NULL;
	spinlock_unlock(&d->claim_lock);
	return claimed;
}

static bool range_bounds(gendisk*d,sector_t*start,sector_t count);

bool blk_write_protected_range(gendisk*d,sector_t start,sector_t count){
	return blk_write_protected_range_owner(d,start,count,NULL);
}

static bool range_bounds(gendisk*d,sector_t*start,sector_t count){
	if(!d||!count||*start>d->capacity||count>d->capacity-*start)return false;
	if(d->start_sector>UINT64_MAX-*start)return false;
	*start+=d->start_sector;
	return *start<=UINT64_MAX-count;
}

bool blk_range_claimed_locked(gendisk*root,gendisk*d){
	sector_t start=0,count;
	if(unlikely(!root||!d))return false;
	count=d->capacity;
	if(unlikely(!count||!range_bounds(d,&start,count)))return false;
	for(blk_range_claim*claim=root->range_claims;claim;claim=claim->next)
		if(start<claim->end&&start+count>claim->start)return true;
	return false;
}

bool blk_range_claimed(gendisk*d,sector_t start,sector_t count){
	gendisk*root=whole_disk(d);
	bool claimed=false;
	if(!root)return true;
	if(!count){
		spinlock_lock(&root->claim_lock);
		claimed=root->claim_holder||root->shared_claim_count;
		spinlock_unlock(&root->claim_lock);
		return claimed;
	}
	if(!range_bounds(d,&start,count))return true;
	spinlock_lock(&root->claim_lock);
	if(root->claim_holder||root->shared_claim_count)claimed=true;
	for(blk_range_claim*claim=root->range_claims;!claimed&&claim;claim=claim->next)
		if(start<claim->end&&start+count>claim->start)claimed=true;
	spinlock_unlock(&root->claim_lock);
	return claimed;
}

/*
 * Whether a mounted partition is only part of the disk. A whole-disk range
 * claim leaves the whole disk to the range checks. A partition claim leaves
 * the rest of the disk, including the partition table, to the whole-disk
 * node, which may not be opened for raw writes.
 */
bool blk_range_claim_partition_locked(gendisk*root){
	sector_t covered=0;
	bool grown=true;
	if(unlikely(!root||!root->capacity))return false;
	while(grown&&covered<root->capacity){
		grown=false;
		for(blk_range_claim*claim=root->range_claims;claim;claim=claim->next)
			if(claim->partition&&claim->start<=covered&&claim->end>covered){
				covered=claim->end;
				grown=true;
			}
	}
	if(covered>=root->capacity)return false;
	for(blk_range_claim*claim=root->range_claims;claim;claim=claim->next)
		if(claim->partition&&claim->end>claim->start)return true;
	return false;
}

int blk_write_fence_set(gendisk*d,const blk_write_fence*fence){
	gendisk*root=whole_disk(d);
	sector_t start=0;
	if(!root||!fence||!fence->owner||!fence->allowed||!fence->unit_sectors||
		!fence->units||fence->units>d->capacity/fence->unit_sectors||!range_bounds(d,&start,d->capacity))
		return EINVAL;
	int r=EPERM;
	spinlock_lock(&root->claim_lock);
	for(blk_range_claim*c=root->range_claims;c;c=c->next)
		if(!c->shared&&c->holder==fence->owner&&start==c->start&&d->capacity==c->end-start){r=0;break;}
	if(!r&&d->write_fence&&d->write_fence->owner!=fence->owner)r=EBUSY;
	if(!r){
		if(!d->write_fence)root->write_fence_count++;
		d->write_fence=fence;
	}
	spinlock_unlock(&root->claim_lock);
	return r;
}

static void fence_clear_locked(gendisk*d,gendisk*root,void*owner){
	if(d->write_fence&&d->write_fence->owner==owner){
		d->write_fence=NULL;
		root->write_fence_count--;
	}
}

void blk_write_fence_clear(gendisk*d,void*owner){
	gendisk*root=whole_disk(d);
	if(!root)return;
	spinlock_lock(&root->claim_lock);
	fence_clear_locked(d,root,owner);
	spinlock_unlock(&root->claim_lock);
}

bool blk_range_claim_partial_locked(gendisk*root){
	sector_t covered=0;
	bool grown=true;
	if(unlikely(!root||!root->capacity))return false;
	while(grown&&covered<root->capacity){
		grown=false;
		for(blk_range_claim*claim=root->range_claims;claim;claim=claim->next)
			if(claim->start<=covered&&claim->end>covered){
				covered=claim->end;
				grown=true;
			}
	}
	if(covered>=root->capacity)return false;
	for(blk_range_claim*claim=root->range_claims;claim;claim=claim->next)
		if(claim->end>claim->start)return true;
	return false;
}

static bool write_protected_range_owner(
	gendisk*d,sector_t start,sector_t count,void*owner,bool raw
){
	gendisk*root=whole_disk(d);
	sector_t end;
	bool protected=false,owned=false;
	if(unlikely(!root||!range_bounds(d,&start,count)))return true;
	end=start+count;
	if(blk_disk_read_only(d)&&!d->erase_read_only)return true;
	spinlock_lock(&root->claim_lock);
	if(raw){
		spinlock_unlock(&root->claim_lock);
		return false;
	}
	protected=root->shared_claim_count!=0;
	for(blk_range_claim*claim=root->range_claims;claim;claim=claim->next){
		if(start<claim->end&&end>claim->start&&(claim->shared||claim->holder!=owner)){
			protected=true;
			break;
		}
		if(claim->holder==owner&&!claim->shared&&start>=claim->start&&end<=claim->end)
			owned=true;
	}
	if(root->transaction_owner){
		if(root->transaction_owner==owner&&root->transaction_disk==d&&
			start>=root->transaction_start&&end<=root->transaction_start+root->transaction_count)
			protected=false;
		else protected=true;
	}else if(root->claim_holder&&root->claim_holder!=owner&&
	   (root->claim_holder!=root->raw_owner||!owned))protected=true;
	spinlock_unlock(&root->claim_lock);
	return protected;
}

bool blk_write_protected_range_owner(
	gendisk*d,sector_t start,sector_t count,void*owner
){
	return write_protected_range_owner(d,start,count,owner,false);
}

static int claim_range(gendisk*d,void*holder,sector_t start,sector_t count,bool shared){
	gendisk*root=whole_disk(d);
	sector_t end;
	blk_range_claim*claim;
	int r=0;
	if(unlikely(!root||!holder||!range_bounds(d,&start,count)))RET(EINVAL);
	end=start+count;
	if(unlikely(!(claim=malloc(sizeof(*claim)))))RET(ENOMEM);
	spinlock_lock(&root->claim_lock);
	if(root->rescan_active||root->raw_owner||
	   (root->claim_holder&&(shared||root->claim_holder!=holder))||
	   (!shared&&root->shared_claim_count))r=EBUSY;
	if(!r)for(blk_range_claim*cur=root->range_claims;cur;cur=cur->next)
		if(start<cur->end&&end>cur->start&&cur->holder!=holder&&!(shared&&cur->shared)){
			r=EBUSY;
			break;
		}
	if(!r){
		claim->holder=holder;
		if(!root->raw_claim_token&&
			(!root->claim_holder||root->claim_holder==holder))
			root->raw_claim_token=holder;
		claim->shared=shared;
		claim->partition=d!=root;
		claim->start=start;
		claim->end=end;
		claim->next=root->range_claims;
		root->range_claims=claim;
	}
	spinlock_unlock(&root->claim_lock);
	if(r)free(claim);
	return r;
}

int blk_claim_range(gendisk*d,void*holder,sector_t start,sector_t count){
	return claim_range(d,holder,start,count,false);
}

int blk_claim_range_shared(gendisk*d,void*holder,sector_t start,sector_t count){
	return claim_range(d,holder,start,count,true);
}

int blk_convert_range(gendisk*d,void*holder,sector_t start,sector_t count,bool shared){
	gendisk*root=whole_disk(d);
	blk_range_claim*owned=NULL;
	int r=0;
	if(!root||!holder||!range_bounds(d,&start,count))return EINVAL;
	sector_t end=start+count;
	spinlock_lock(&root->claim_lock);
	for(blk_range_claim*cur=root->range_claims;cur;cur=cur->next){
		if(start>=cur->end||end<=cur->start)continue;
		if(cur->holder==holder&&cur->start==start&&cur->end==end&&!owned)
			owned=cur;
		else if(!shared||!cur->shared||cur->holder==holder)r=EBUSY;
	}
	if(!owned)r=ENOENT;
	else if(owned->shared==shared)r=EINVAL;
	else if(root->claim_holder||(!shared&&root->shared_claim_count))r=EBUSY;
	if(!r)owned->shared=shared;
	spinlock_unlock(&root->claim_lock);
	return r;
}

int blk_release_range_checked(gendisk*d,void*holder,sector_t start,sector_t count){
	gendisk*root=whole_disk(d);
	sector_t end;
	blk_range_claim*claim=NULL;
	if(unlikely(!root||!holder||!range_bounds(d,&start,count)))return EINVAL;
	end=start+count;
	spinlock_lock(&root->claim_lock);
	for(blk_range_claim**link=&root->range_claims;*link;link=&(*link)->next)
		if((*link)->holder==holder&&(*link)->start==start&&(*link)->end==end){
			claim=*link;
			*link=claim->next;
			fence_clear_locked(d,root,holder);
			break;
		}
	spinlock_unlock(&root->claim_lock);
	if(!claim)return ENOENT;
	free(claim);
	return 0;
}

void blk_release_range(gendisk*d,void*holder,sector_t start,sector_t count){
	(void)blk_release_range_checked(d,holder,start,count);
}

void blk_release_holder(gendisk*d,void*holder){
	gendisk*root=whole_disk(d);
	blk_range_claim*released=NULL;
	if(unlikely(!root||!holder))return;
	spinlock_lock(&root->claim_lock);
	for(blk_range_claim**link=&root->range_claims;*link;){
		blk_range_claim*claim=*link;
		if(claim->holder!=holder){
			link=&claim->next;
			continue;
		}
		*link=claim->next;
		claim->next=released;
		released=claim;
	}
	spinlock_unlock(&root->claim_lock);
	while(released){
		blk_range_claim*next=released->next;
		free(released);
		released=next;
	}
}
