/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "mm-lmk"
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/lmk.h>
#include<kernel/mm/page.h>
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
	bool pending;
	uint64_t generation;
	uint64_t pending_generation;
	uint64_t observation_sequence;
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
	bool test_mode;
	bool test_sample_valid;
	mm_lmk_sample test_sample;
	uint64_t test_now_ms;
	bool test_notify;
	mm_lmk_test_publish_fn test_publish_hook;
	bool test_publishers;
	bool test_reclaim_context;
	bool test_publish_in_reclaim;
#endif
}mm_lmk_state;

static void mm_lmk_workfn(work_struct*work);
static void mm_lmk_publish_workfn(work_struct*work);
static mm_lmk_state lmk={
	.lock=spinlock_initiator,
	.work={.work={.func=mm_lmk_workfn},.timer=ktimer_initiator(delayed_work_timer_fn)},
	.publish_work={.func=mm_lmk_publish_workfn},
};

static bool mm_lmk_allowed(unsigned order,uint32_t flags,bool unrestricted){
	uint32_t required=MM_ALLOC_RECLAIM|MM_ALLOC_OOM;
	return order==0&&unrestricted&&(flags&required)==required&&
		!(flags&(MM_ALLOC_RESERVE|MM_ALLOC_MOVABLE));
}

static mm_lmk_sample mm_lmk_sample_now(void){
	mm_lmk_sample sample;
	mm_page_pressure_snapshot snapshot;
	uint64_t observation=__atomic_add_fetch(
		&lmk.observation_sequence,1,__ATOMIC_RELAXED
	);
#ifdef CONFIG_MM_SELFTEST
	spinlock_lock(&lmk.lock);
	if(lmk.test_mode&&lmk.test_sample_valid){
		sample=lmk.test_sample;
		spinlock_unlock(&lmk.lock);
		return sample;
	}
	spinlock_unlock(&lmk.lock);
#endif
	mm_page_pressure_snapshot_get(&snapshot);
	sample.free_pages=snapshot.free_pages;
	sample.low_pages=snapshot.watermarks.low;
	sample.high_pages=snapshot.watermarks.high;
	sample.observation=observation;
	sample.pressure_generation=snapshot.generation;
	return sample;
}

static bool mm_lmk_sample_current(const mm_lmk_sample*sample){
#ifdef CONFIG_MM_SELFTEST
	spinlock_lock(&lmk.lock);
	bool test_mode=lmk.test_mode;
	spinlock_unlock(&lmk.lock);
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
	mm_lmk_state_notify_fn state_notify;
	mm_lmk_event_notify_fn event_notify;
#ifdef CONFIG_MM_SELFTEST
	mm_lmk_test_publish_fn test_publish_hook;
	bool test_mode,test_publishers,test_reclaim_context;
#endif
	(void)work;
	spinlock_lock(&lmk.lock);
	if(!lmk.publish_pending){
		spinlock_unlock(&lmk.lock);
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
	spinlock_unlock(&lmk.lock);
#ifdef CONFIG_MM_SELFTEST
	if(test_mode&&test_publish_hook){
		if(test_reclaim_context){
			spinlock_lock(&lmk.lock);
			lmk.test_publish_in_reclaim=true;
			spinlock_unlock(&lmk.lock);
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
	if(!mm_lmk_sample_valid(&sample)||!mm_lmk_sample_current(&sample))return;
	spinlock_lock(&lmk.lock);
	if((worker&&worker_generation!=lmk.generation)||
		sample.observation<=lmk.last_observation){
		spinlock_unlock(&lmk.lock);
		return;
	}
	lmk.last_observation=sample.observation;
	if(sample.free_pages<sample.low_pages){
		if(worker&&!lmk.status.low){
			lmk.status.low=true;
			lmk.status.episode++;
			lmk.status.sequence++;
			changed=lmk.status;
			kind="low";
			publish=true;
			if(!lmk.pending)mm_lmk_arm_locked(LMK_RECHECK_DELAY_MS);
		}else if(!lmk.status.low&&!lmk.pending)
			mm_lmk_arm_locked(LMK_CONFIRM_DELAY_MS);
		else if(lmk.status.low&&!lmk.pending)mm_lmk_arm_locked(LMK_RECHECK_DELAY_MS);
	}else if(!lmk.status.low){
		if(lmk.pending)mm_lmk_cancel_locked();
	}else if(sample.free_pages>=sample.high_pages){
		lmk.status.low=false;
		lmk.status.sequence++;
		changed=lmk.status;
		kind="normal";
		publish=true;
		if(lmk.pending)mm_lmk_cancel_locked();
	}else if(!lmk.pending)mm_lmk_arm_locked(LMK_RECHECK_DELAY_MS);
	if(publish)mm_lmk_queue_publish_locked(&changed,kind);
	spinlock_unlock(&lmk.lock);
}

static void mm_lmk_observe(mm_lmk_sample sample){
	mm_lmk_apply_sample(sample,0,false);
}

static void mm_lmk_workfn(work_struct*work){
	mm_lmk_sample sample;
	uint64_t generation;
	(void)work;
	spinlock_lock(&lmk.lock);
	if(!lmk.pending){
		spinlock_unlock(&lmk.lock);
		return;
	}
	generation=lmk.pending_generation;
	lmk.pending=false;
	spinlock_unlock(&lmk.lock);
	sample=mm_lmk_sample_now();
	mm_lmk_apply_sample(sample,generation,true);
}

void mm_lmk_post_reclaim(unsigned order,uint32_t alloc_flags,bool unrestricted){
	if(!mm_lmk_allowed(order,alloc_flags,unrestricted))return;
	mm_lmk_observe(mm_lmk_sample_now());
}

void mm_lmk_status_get(mm_lmk_status*status){
	if(!status)return;
	spinlock_lock(&lmk.lock);
	*status=lmk.status;
	spinlock_unlock(&lmk.lock);
}

void mm_lmk_bind_publishers(
	mm_lmk_state_notify_fn state_notify,mm_lmk_event_notify_fn event_notify
){
	spinlock_lock(&lmk.lock);
	lmk.state_notify=state_notify;
	lmk.event_notify=event_notify;
	spinlock_unlock(&lmk.lock);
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
	spinlock_lock(&lmk.lock);
	lmk.status=(mm_lmk_status){0};
	lmk.pending=false;
	lmk.publish_pending=false;
	lmk.generation++;
	lmk.observation_sequence=0;
	lmk.last_observation=0;
	lmk.due_ms=0;
	lmk.test_mode=true;
	lmk.test_sample_valid=false;
	lmk.test_now_ms=0;
	lmk.test_notify=false;
	lmk.test_publishers=false;
	lmk.test_reclaim_context=false;
	lmk.test_publish_in_reclaim=false;
	spinlock_unlock(&lmk.lock);
}

void mm_lmk_test_finish(void){
	cancel_delayed_work_sync(&lmk.work);
	cancel_work_sync(&lmk.publish_work);
	spinlock_lock(&lmk.lock);
	lmk.status=(mm_lmk_status){0};
	lmk.pending=false;
	lmk.publish_pending=false;
	lmk.generation++;
	lmk.observation_sequence=0;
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
	spinlock_unlock(&lmk.lock);
}

void mm_lmk_test_set_publish_hook(mm_lmk_test_publish_fn hook){
	spinlock_lock(&lmk.lock);
	lmk.test_publish_hook=hook;
	spinlock_unlock(&lmk.lock);
}

void mm_lmk_test_set_publishers(bool enabled){
	spinlock_lock(&lmk.lock);
	lmk.test_publishers=enabled;
	spinlock_unlock(&lmk.lock);
}

void mm_lmk_test_drain_publish(void){
	mm_lmk_publish_workfn(&lmk.publish_work);
}

bool mm_lmk_test_publish_during_reclaim(void){
	bool value;
	spinlock_lock(&lmk.lock);
	value=lmk.test_publish_in_reclaim;
	spinlock_unlock(&lmk.lock);
	return value;
}

void mm_lmk_test_post_reclaim_ordered(
	unsigned order,uint32_t alloc_flags,bool unrestricted,
	size_t free_pages,size_t low_pages,size_t high_pages,
	uint64_t now_ms,uint64_t observation
){
	spinlock_lock(&lmk.lock);
	lmk.test_sample=mm_lmk_test_sample_locked(
		free_pages,low_pages,high_pages,now_ms,observation
	);
	lmk.test_sample_valid=true;
	lmk.test_now_ms=now_ms;
	lmk.test_reclaim_context=true;
	spinlock_unlock(&lmk.lock);
	mm_lmk_post_reclaim(order,alloc_flags,unrestricted);
	spinlock_lock(&lmk.lock);
	lmk.test_reclaim_context=false;
	spinlock_unlock(&lmk.lock);
}

void mm_lmk_test_post_reclaim(
	unsigned order,uint32_t alloc_flags,bool unrestricted,
	size_t free_pages,size_t low_pages,size_t high_pages,uint64_t now_ms
){
	uint64_t observation;
	spinlock_lock(&lmk.lock);
	observation=++lmk.observation_sequence;
	spinlock_unlock(&lmk.lock);
	mm_lmk_test_post_reclaim_ordered(
		order,alloc_flags,unrestricted,free_pages,low_pages,high_pages,
		now_ms,observation
	);
}

void mm_lmk_test_run_ordered(
	size_t free_pages,size_t low_pages,size_t high_pages,
	uint64_t now_ms,uint64_t observation
){
	bool due;
	spinlock_lock(&lmk.lock);
	lmk.test_sample=mm_lmk_test_sample_locked(
		free_pages,low_pages,high_pages,now_ms,observation
	);
	lmk.test_sample_valid=true;
	lmk.test_now_ms=now_ms;
	due=lmk.pending&&now_ms>=lmk.due_ms;
	spinlock_unlock(&lmk.lock);
	if(due)mm_lmk_workfn(&lmk.work.work);
}

void mm_lmk_test_run(
	size_t free_pages,size_t low_pages,size_t high_pages,uint64_t now_ms
){
	uint64_t observation;
	spinlock_lock(&lmk.lock);
	observation=++lmk.observation_sequence;
	spinlock_unlock(&lmk.lock);
	mm_lmk_test_run_ordered(
		free_pages,low_pages,high_pages,now_ms,observation
	);
}

void mm_lmk_test_interleave(
	size_t old_free,size_t old_low,size_t old_high,uint64_t old_observation,
	size_t new_free,size_t new_low,size_t new_high,uint64_t new_observation
){
	mm_lmk_sample old_sample,new_sample;
	uint64_t generation;
	spinlock_lock(&lmk.lock);
	lmk.pending=true;
	lmk.pending_generation=++lmk.generation;
	generation=lmk.pending_generation;
	lmk.pending=false;
	old_sample=mm_lmk_test_sample_locked(
		old_free,old_low,old_high,0,old_observation
	);
	new_sample=mm_lmk_test_sample_locked(
		new_free,new_low,new_high,0,new_observation
	);
	spinlock_unlock(&lmk.lock);
	mm_lmk_observe(new_sample);
	mm_lmk_apply_sample(old_sample,generation,true);
}
#endif
