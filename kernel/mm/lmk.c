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
}mm_lmk_sample;

typedef struct mm_lmk_state{
	spinlock lock;
	mm_lmk_status status;
	bool pending;
	uint64_t generation;
	uint64_t pending_generation;
	uint64_t due_ms;
	delayed_work work;
	mm_lmk_state_notify_fn state_notify;
	mm_lmk_event_notify_fn event_notify;
#ifdef CONFIG_MM_SELFTEST
	bool test_mode;
	bool test_sample_valid;
	mm_lmk_sample test_sample;
	uint64_t test_now_ms;
	bool test_notify;
#endif
}mm_lmk_state;

static void mm_lmk_workfn(work_struct*work);
static mm_lmk_state lmk={
	.lock=spinlock_initiator,
	.work={.work={.func=mm_lmk_workfn},.timer=ktimer_initiator(delayed_work_timer_fn)},
};

static bool mm_lmk_allowed(unsigned order,uint32_t flags,bool unrestricted){
	uint32_t required=MM_ALLOC_RECLAIM|MM_ALLOC_OOM;
	return order==0&&unrestricted&&(flags&required)==required&&
		!(flags&(MM_ALLOC_RESERVE|MM_ALLOC_MOVABLE));
}

static mm_lmk_sample mm_lmk_sample_now(void){
	mm_lmk_sample sample;
	struct mm_page_watermarks watermarks;
#ifdef CONFIG_MM_SELFTEST
	spinlock_lock(&lmk.lock);
	if(lmk.test_mode&&lmk.test_sample_valid){
		sample=lmk.test_sample;
		spinlock_unlock(&lmk.lock);
		return sample;
	}
	spinlock_unlock(&lmk.lock);
#endif
	mm_page_watermarks_get(&watermarks);
	sample.free_pages=mm_page_free_count();
	sample.low_pages=watermarks.low;
	sample.high_pages=watermarks.high;
	return sample;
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

static void mm_lmk_publish(mm_lmk_status*status,const char*kind){
	mm_lmk_state_notify_fn state_notify;
	mm_lmk_event_notify_fn event_notify;
#ifdef CONFIG_MM_SELFTEST
	bool notify;
#endif
	spinlock_lock(&lmk.lock);
	state_notify=lmk.state_notify;
	event_notify=lmk.event_notify;
#ifdef CONFIG_MM_SELFTEST
	notify=!lmk.test_mode||lmk.test_notify;
#else
	bool notify=true;
#endif
	spinlock_unlock(&lmk.lock);
	if(!notify)return;
	if(state_notify)state_notify(status);
	if(event_notify)event_notify(status,kind);
}

static void mm_lmk_observe(mm_lmk_sample sample){
	mm_lmk_status changed={0};
	const char*kind=NULL;
	bool publish=false;
	spinlock_lock(&lmk.lock);
	if(sample.free_pages<sample.low_pages){
		if(!lmk.status.low&&!lmk.pending)mm_lmk_arm_locked(LMK_CONFIRM_DELAY_MS);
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
	spinlock_unlock(&lmk.lock);
	if(publish)mm_lmk_publish(&changed,kind);
}

static void mm_lmk_workfn(work_struct*work){
	mm_lmk_sample sample;
	mm_lmk_status changed={0};
	const char*kind=NULL;
	uint64_t generation;
	bool publish=false;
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
	spinlock_lock(&lmk.lock);
	if(generation!=lmk.generation){
		spinlock_unlock(&lmk.lock);
		return;
	}
	if(sample.free_pages<sample.low_pages){
		if(!lmk.status.low){
			lmk.status.low=true;
			lmk.status.episode++;
			lmk.status.sequence++;
			changed=lmk.status;
			kind="low";
			publish=true;
		}
		if(!lmk.pending)mm_lmk_arm_locked(LMK_RECHECK_DELAY_MS);
	}else if(lmk.status.low&&sample.free_pages>=sample.high_pages){
		lmk.status.low=false;
		lmk.status.sequence++;
		changed=lmk.status;
		kind="normal";
		publish=true;
	}else if(lmk.status.low&&!lmk.pending)mm_lmk_arm_locked(LMK_RECHECK_DELAY_MS);
	spinlock_unlock(&lmk.lock);
	if(publish)mm_lmk_publish(&changed,kind);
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
void mm_lmk_test_begin(void){
	cancel_delayed_work_sync(&lmk.work);
	spinlock_lock(&lmk.lock);
	lmk.status=(mm_lmk_status){0};
	lmk.pending=false;
	lmk.generation++;
	lmk.due_ms=0;
	lmk.test_mode=true;
	lmk.test_sample_valid=false;
	lmk.test_now_ms=0;
	lmk.test_notify=false;
	spinlock_unlock(&lmk.lock);
}

void mm_lmk_test_finish(void){
	cancel_delayed_work_sync(&lmk.work);
	spinlock_lock(&lmk.lock);
	lmk.status=(mm_lmk_status){0};
	lmk.pending=false;
	lmk.generation++;
	lmk.due_ms=0;
	lmk.test_mode=false;
	lmk.test_sample_valid=false;
	lmk.test_now_ms=0;
	lmk.test_notify=false;
	spinlock_unlock(&lmk.lock);
}

void mm_lmk_test_post_reclaim(
	unsigned order,uint32_t alloc_flags,bool unrestricted,
	size_t free_pages,size_t low_pages,size_t high_pages,uint64_t now_ms
){
	spinlock_lock(&lmk.lock);
	lmk.test_sample=(mm_lmk_sample){.free_pages=free_pages,.low_pages=low_pages,.high_pages=high_pages};
	lmk.test_sample_valid=true;
	lmk.test_now_ms=now_ms;
	spinlock_unlock(&lmk.lock);
	mm_lmk_post_reclaim(order,alloc_flags,unrestricted);
}

void mm_lmk_test_run(
	size_t free_pages,size_t low_pages,size_t high_pages,uint64_t now_ms
){
	bool due;
	spinlock_lock(&lmk.lock);
	lmk.test_sample=(mm_lmk_sample){.free_pages=free_pages,.low_pages=low_pages,.high_pages=high_pages};
	lmk.test_sample_valid=true;
	lmk.test_now_ms=now_ms;
	due=lmk.pending&&now_ms>=lmk.due_ms;
	spinlock_unlock(&lmk.lock);
	if(due)mm_lmk_workfn(&lmk.work.work);
}
#endif
