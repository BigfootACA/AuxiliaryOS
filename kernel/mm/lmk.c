/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "mm-lmk"
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/lmk.h>
#include<kernel/mm/page.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>

#define LMK_CONFIRM_DELAY_MS 100U
#define LMK_RECHECK_DELAY_MS 250U

typedef struct mm_lmk_sample{
	size_t free_pages;
	size_t low_pages;
	size_t high_pages;
	uint64_t observation;
	uint64_t pressure_generation;
}mm_lmk_sample;

typedef struct mm_lmk_state{
	spinlock lock;
	mm_lmk_status status;
	bool low;
	bool pending;
	uint64_t generation;
	uint64_t pending_generation;
	uint64_t last_observation;
	uint64_t due_ms;
	delayed_work work;
	work_struct publish_work;
	bool publish_pending;
	mm_lmk_status publish_status;
	const char*publish_kind;
	mm_lmk_state_notify_fn state_notify;
	mm_lmk_event_notify_fn event_notify;
#ifdef CONFIG_MM_SELFTEST
	unsigned test_post_free_count;
	bool test_mode;
	bool test_sample_valid;
	mm_lmk_sample test_sample;
	uint64_t test_now_ms;
	bool test_notify;
	mm_lmk_test_publish_fn test_publish_hook;
	bool test_publishers;
	bool test_reclaim_context;
	bool test_publish_in_reclaim;
	void(*test_sample_hook)(void);
	bool test_sample_observation_override;
	mm_lmk_sample test_snapshot_old;
	mm_lmk_sample test_snapshot_new;
	mm_lmk_sample test_deferred_sample;
	bool test_deferred_sample_valid;
#endif
}mm_lmk_state;

static void mm_lmk_workfn(work_struct*work);
static void mm_lmk_publish_workfn(work_struct*work);
static mm_lmk_state lmk={
	.lock=spinlock_initiator,
	.work={.work={.func=mm_lmk_workfn},.timer=ktimer_initiator(delayed_work_timer_fn)},
	.publish_work={.func=mm_lmk_publish_workfn},
};

static void mm_lmk_set_low_locked(bool low){
	lmk.status.low=low;
	__atomic_store_n(&lmk.low,low,__ATOMIC_RELEASE);
}

static bool mm_lmk_allowed(unsigned order,uint32_t flags,bool unrestricted){
	uint32_t required=MM_ALLOC_RECLAIM|MM_ALLOC_OOM;
	return order==0&&unrestricted&&(flags&required)==required&&
		!(flags&(MM_ALLOC_RESERVE|MM_ALLOC_MOVABLE));
}

#ifdef CONFIG_MM_SELFTEST
static void mm_lmk_test_snapshot_interleave_hook(void);
#endif

static mm_lmk_sample mm_lmk_sample_now(void){
	mm_lmk_sample sample;
	mm_page_pressure_snapshot snapshot;
#ifdef CONFIG_MM_SELFTEST
	void(*test_hook)(void);
	uintn_t flags;
	flags=spinlock_lock_irqsave(&lmk.lock);
	test_hook=lmk.test_mode?lmk.test_sample_hook:NULL;
	lmk.test_sample_hook=NULL;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	if(test_hook)test_hook();
#endif
	mm_page_pressure_snapshot_get(&snapshot);
#ifdef CONFIG_MM_SELFTEST
	flags=spinlock_lock_irqsave(&lmk.lock);
	if(lmk.test_mode&&lmk.test_sample_valid){
		sample=lmk.test_sample;
		if(!lmk.test_sample_observation_override)
			sample.observation=snapshot.observation;
		sample.pressure_generation=snapshot.generation;
		spinlock_unlock_irqrestore(&lmk.lock,flags);
		return sample;
	}
	spinlock_unlock_irqrestore(&lmk.lock,flags);
#endif
	sample.free_pages=snapshot.free_pages;
	sample.low_pages=snapshot.watermarks.low;
	sample.high_pages=snapshot.watermarks.high;
	sample.observation=snapshot.observation;
	sample.pressure_generation=snapshot.generation;
	return sample;
}

static bool mm_lmk_sample_current(const mm_lmk_sample*sample){
#ifdef CONFIG_MM_SELFTEST
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	bool test_mode=lmk.test_mode;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	if(test_mode)return true;
#endif
	mm_page_pressure_snapshot snapshot;
	mm_page_pressure_snapshot_get(&snapshot);
	return snapshot.generation==sample->pressure_generation;
}

static bool mm_lmk_sample_valid(const mm_lmk_sample*sample){
	return sample->low_pages<=sample->high_pages;
}

static uint64_t mm_lmk_now_locked(void){
#ifdef CONFIG_MM_SELFTEST
	if(lmk.test_mode)return lmk.test_now_ms;
#endif
	return timer_read_milliseconds();
}

static void mm_lmk_arm_locked(uint64_t delay){
	uint64_t now=mm_lmk_now_locked();
	lmk.pending=true;
	lmk.pending_generation=++lmk.generation;
	lmk.due_ms=timer_deadline(now,delay);
#ifdef CONFIG_MM_SELFTEST
	if(lmk.test_mode)return;
#endif
	(void)mod_delayed_work(system_wq,&lmk.work,delay);
}

static void mm_lmk_cancel_locked(void){
	lmk.pending=false;
	lmk.pending_generation=++lmk.generation;
	lmk.due_ms=0;
#ifdef CONFIG_MM_SELFTEST
	if(lmk.test_mode)return;
#endif
	(void)cancel_delayed_work(&lmk.work);
}

static void mm_lmk_queue_publish_locked(
	const mm_lmk_status*status,const char*kind
){
	lmk.publish_status=*status;
	lmk.publish_kind=kind;
	lmk.publish_pending=true;
#ifdef CONFIG_MM_SELFTEST
	if(lmk.test_mode)return;
#endif
	(void)queue_work(system_wq,&lmk.publish_work);
}

static void mm_lmk_publish_workfn(work_struct*work){
	mm_lmk_status status;
	const char*kind;
	uintn_t flags;
	mm_lmk_state_notify_fn state_notify;
	mm_lmk_event_notify_fn event_notify;
#ifdef CONFIG_MM_SELFTEST
	mm_lmk_test_publish_fn test_publish_hook;
	bool test_mode,test_publishers,test_reclaim_context;
#endif
	(void)work;
	/* An interrupt handler that frees pages takes it as well. */
	flags=spinlock_lock_irqsave(&lmk.lock);
	if(!lmk.publish_pending){
		spinlock_unlock_irqrestore(&lmk.lock,flags);
		return;
	}
	lmk.publish_pending=false;
	status=lmk.publish_status;
	kind=lmk.publish_kind;
	state_notify=lmk.state_notify;
	event_notify=lmk.event_notify;
#ifdef CONFIG_MM_SELFTEST
	test_publish_hook=lmk.test_publish_hook;
	test_mode=lmk.test_mode;
	test_publishers=lmk.test_publishers;
	test_reclaim_context=lmk.test_reclaim_context;
#endif
	spinlock_unlock_irqrestore(&lmk.lock,flags);
#ifdef CONFIG_MM_SELFTEST
	if(test_mode&&test_publish_hook){
		if(test_reclaim_context){
			flags=spinlock_lock_irqsave(&lmk.lock);
			lmk.test_publish_in_reclaim=true;
			spinlock_unlock_irqrestore(&lmk.lock,flags);
		}
		test_publish_hook(&status,kind);
	}
	if(test_mode&&!test_publishers)return;
#endif
	if(state_notify)state_notify(&status);
	if(event_notify)event_notify(&status,kind);
}

static void mm_lmk_apply_sample(
	mm_lmk_sample sample,uint64_t worker_generation,bool worker
){
	mm_lmk_status changed={0};
	const char*kind=NULL;
	bool publish=false;
	uintn_t flags;
	if(!mm_lmk_sample_valid(&sample)||!mm_lmk_sample_current(&sample)){
		if(worker){
			flags=spinlock_lock_irqsave(&lmk.lock);
			if(worker_generation==lmk.generation&&!lmk.pending)
				mm_lmk_arm_locked(lmk.status.low?LMK_RECHECK_DELAY_MS:
					LMK_CONFIRM_DELAY_MS);
			spinlock_unlock_irqrestore(&lmk.lock,flags);
		}
		return;
	}
	flags=spinlock_lock_irqsave(&lmk.lock);
	if((worker&&worker_generation!=lmk.generation)||
		sample.observation<=lmk.last_observation){
		spinlock_unlock_irqrestore(&lmk.lock,flags);
		return;
	}
	lmk.last_observation=sample.observation;
	if(sample.free_pages<sample.low_pages){
		if(worker&&!lmk.status.low){
			mm_lmk_set_low_locked(true);
			lmk.status.episode++;
			lmk.status.sequence++;
			changed=lmk.status;
			kind="low";
			publish=true;
		}else if(!worker&&!lmk.status.low&&!lmk.pending)
			mm_lmk_arm_locked(LMK_CONFIRM_DELAY_MS);
	}else if(!lmk.status.low){
		if(lmk.pending)mm_lmk_cancel_locked();
	}else if(sample.free_pages>=sample.high_pages){
		mm_lmk_set_low_locked(false);
		lmk.status.sequence++;
		changed=lmk.status;
		kind="normal";
		publish=true;
		if(lmk.pending)mm_lmk_cancel_locked();
	}
	if(publish)mm_lmk_queue_publish_locked(&changed,kind);
	spinlock_unlock_irqrestore(&lmk.lock,flags);
}

static void mm_lmk_observe(mm_lmk_sample sample){
	mm_lmk_apply_sample(sample,0,false);
}

static void mm_lmk_workfn(work_struct*work){
	mm_lmk_sample sample;
	uint64_t generation;
	uintn_t flags;
	(void)work;
	flags=spinlock_lock_irqsave(&lmk.lock);
	if(!lmk.pending){
		spinlock_unlock_irqrestore(&lmk.lock,flags);
		return;
	}
	generation=lmk.pending_generation;
	lmk.pending=false;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	sample=mm_lmk_sample_now();
	mm_lmk_apply_sample(sample,generation,true);
}

void mm_lmk_post_reclaim(unsigned order,uint32_t alloc_flags,bool unrestricted){
	if(!mm_lmk_allowed(order,alloc_flags,unrestricted))return;
	mm_lmk_observe(mm_lmk_sample_now());
}

static void mm_lmk_observe_free(const mm_page_pressure_snapshot*snapshot,size_t free_pages){
	mm_lmk_observe((mm_lmk_sample){
		.free_pages=free_pages,.low_pages=snapshot->watermarks.low,
		.high_pages=snapshot->watermarks.high,
		.observation=snapshot->observation,
		.pressure_generation=snapshot->generation,
	});
}

void mm_lmk_run_deferred(void){
	mm_page_pressure_snapshot snapshot;
	if(!__atomic_load_n(&lmk.low,__ATOMIC_ACQUIRE))return;
	mm_page_pressure_snapshot_get(&snapshot);
	/* Pages taken again since: the free that crosses it next reports it. */
	if(snapshot.free_pages>=snapshot.watermarks.high)mm_lmk_observe_free(&snapshot,snapshot.free_pages);
}

void mm_lmk_post_free(size_t before,size_t after){
	mm_page_pressure_snapshot snapshot;
	if(after<before)return;
#ifdef CONFIG_MM_SELFTEST
	__atomic_add_fetch(&lmk.test_post_free_count,1U,__ATOMIC_RELAXED);
#endif
	if(!__atomic_load_n(&lmk.low,__ATOMIC_ACQUIRE))return;
	mm_page_pressure_snapshot_get(&snapshot);
	if(before>=snapshot.watermarks.high||after<snapshot.watermarks.high)return;
	/* lmk.lock is held while queuing work, which takes sched_lock. */
	if(!sched_unlock_defer(SCHED_UNLOCK_LMK))mm_lmk_observe_free(&snapshot,after);
}

void mm_lmk_status_get(mm_lmk_status*status){
	uintn_t flags;
	if(!status)return;
	flags=spinlock_lock_irqsave(&lmk.lock);
	*status=lmk.status;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
}

void mm_lmk_bind_publishers(
	mm_lmk_state_notify_fn state_notify,mm_lmk_event_notify_fn event_notify
){
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.state_notify=state_notify;
	lmk.event_notify=event_notify;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
}

#ifdef CONFIG_MM_SELFTEST
static mm_lmk_sample mm_lmk_test_sample_locked(
	size_t free_pages,size_t low_pages,size_t high_pages,
	uint64_t now_ms,uint64_t observation
){
	(void)now_ms;
	return (mm_lmk_sample){
		.free_pages=free_pages,.low_pages=low_pages,.high_pages=high_pages,
		.observation=observation,.pressure_generation=0,
	};
}

void mm_lmk_test_begin(void){
	cancel_delayed_work_sync(&lmk.work);
	cancel_work_sync(&lmk.publish_work);
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.status=(mm_lmk_status){0};
	mm_lmk_set_low_locked(false);
	__atomic_store_n(&lmk.test_post_free_count,0U,__ATOMIC_RELAXED);
	lmk.pending=false;
	lmk.publish_pending=false;
	lmk.generation++;
	lmk.last_observation=0;
	lmk.due_ms=0;
	lmk.test_mode=true;
	lmk.test_sample_valid=false;
	lmk.test_now_ms=0;
	lmk.test_notify=false;
	lmk.test_publishers=false;
	lmk.test_reclaim_context=false;
	lmk.test_publish_in_reclaim=false;
	lmk.test_sample_hook=NULL;
	lmk.test_sample_observation_override=false;
	lmk.test_deferred_sample_valid=false;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
}

void mm_lmk_test_finish(void){
	cancel_delayed_work_sync(&lmk.work);
	cancel_work_sync(&lmk.publish_work);
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.status=(mm_lmk_status){0};
	mm_lmk_set_low_locked(false);
	lmk.pending=false;
	lmk.publish_pending=false;
	lmk.generation++;
	lmk.last_observation=0;
	lmk.due_ms=0;
	lmk.test_mode=false;
	lmk.test_sample_valid=false;
	lmk.test_now_ms=0;
	lmk.test_notify=false;
	lmk.test_publishers=false;
	lmk.test_reclaim_context=false;
	lmk.test_publish_in_reclaim=false;
	lmk.test_publish_hook=NULL;
	lmk.test_sample_hook=NULL;
	lmk.test_sample_observation_override=false;
	lmk.test_deferred_sample_valid=false;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
}

void mm_lmk_test_set_publish_hook(mm_lmk_test_publish_fn hook){
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_publish_hook=hook;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
}

void mm_lmk_test_set_publishers(bool enabled){
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_publishers=enabled;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
}

void mm_lmk_test_drain_publish(void){
	mm_lmk_publish_workfn(&lmk.publish_work);
}

bool mm_lmk_test_publish_during_reclaim(void){
	bool value;
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	value=lmk.test_publish_in_reclaim;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	return value;
}

void mm_lmk_test_post_reclaim_ordered(
	unsigned order,uint32_t alloc_flags,bool unrestricted,
	size_t free_pages,size_t low_pages,size_t high_pages,
	uint64_t now_ms,uint64_t observation
){
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_sample=mm_lmk_test_sample_locked(
		free_pages,low_pages,high_pages,now_ms,observation
	);
	lmk.test_sample_valid=true;
	lmk.test_sample_observation_override=true;
	lmk.test_now_ms=now_ms;
	lmk.test_reclaim_context=true;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	mm_lmk_post_reclaim(order,alloc_flags,unrestricted);
	flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_reclaim_context=false;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
}

void mm_lmk_test_post_reclaim(
	unsigned order,uint32_t alloc_flags,bool unrestricted,
	size_t free_pages,size_t low_pages,size_t high_pages,uint64_t now_ms
){
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_sample=mm_lmk_test_sample_locked(
		free_pages,low_pages,high_pages,now_ms,0
	);
	lmk.test_sample_valid=true;
	lmk.test_sample_observation_override=false;
	lmk.test_now_ms=now_ms;
	lmk.test_reclaim_context=true;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	mm_lmk_post_reclaim(order,alloc_flags,unrestricted);
	flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_reclaim_context=false;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
}

void mm_lmk_test_run_ordered(
	size_t free_pages,size_t low_pages,size_t high_pages,
	uint64_t now_ms,uint64_t observation
){
	bool due;
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_sample=mm_lmk_test_sample_locked(
		free_pages,low_pages,high_pages,now_ms,observation
	);
	lmk.test_sample_valid=true;
	lmk.test_sample_observation_override=true;
	lmk.test_now_ms=now_ms;
	due=lmk.pending&&now_ms>=lmk.due_ms;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	if(due)mm_lmk_workfn(&lmk.work.work);
}

void mm_lmk_test_run(
	size_t free_pages,size_t low_pages,size_t high_pages,uint64_t now_ms
){
	bool due;
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_sample=mm_lmk_test_sample_locked(
		free_pages,low_pages,high_pages,now_ms,0
	);
	lmk.test_sample_valid=true;
	lmk.test_sample_observation_override=false;
	lmk.test_now_ms=now_ms;
	due=lmk.pending&&now_ms>=lmk.due_ms;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	if(due)mm_lmk_workfn(&lmk.work.work);
}

void mm_lmk_test_interleave(
	size_t old_free,size_t old_low,size_t old_high,
	size_t new_free,size_t new_low,size_t new_high
){
	mm_lmk_sample new_sample,deferred_sample;
	bool deferred_valid;
	uint64_t generation;
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_snapshot_old=mm_lmk_test_sample_locked(
		old_free,old_low,old_high,0,0
	);
	lmk.test_snapshot_new=mm_lmk_test_sample_locked(
		new_free,new_low,new_high,0,0
	);
	lmk.test_sample=lmk.test_snapshot_old;
	lmk.test_sample_valid=true;
	lmk.test_sample_observation_override=false;
	lmk.test_deferred_sample_valid=false;
	lmk.test_sample_hook=mm_lmk_test_snapshot_interleave_hook;
	generation=lmk.generation;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	new_sample=mm_lmk_sample_now();
	mm_lmk_apply_sample(new_sample,generation,true);
	flags=spinlock_lock_irqsave(&lmk.lock);
	deferred_sample=lmk.test_deferred_sample;
	deferred_valid=lmk.test_deferred_sample_valid;
	lmk.test_deferred_sample_valid=false;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	if(deferred_valid)mm_lmk_apply_sample(deferred_sample,0,false);
}

static void mm_lmk_test_snapshot_interleave_hook(void){
	mm_lmk_sample sample;
	uintn_t flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_sample=lmk.test_snapshot_old;
	lmk.test_sample_observation_override=false;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
	sample=mm_lmk_sample_now();
	flags=spinlock_lock_irqsave(&lmk.lock);
	lmk.test_deferred_sample=sample;
	lmk.test_deferred_sample_valid=true;
	lmk.test_sample=lmk.test_snapshot_new;
	lmk.test_sample_observation_override=false;
	spinlock_unlock_irqrestore(&lmk.lock,flags);
}

unsigned mm_lmk_test_post_free_count(void){
	return __atomic_load_n(&lmk.test_post_free_count,__ATOMIC_RELAXED);
}
#endif
