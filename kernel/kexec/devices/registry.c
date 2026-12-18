/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"device-handoff-private.h"
#include<kernel/core/kernel.h>
#include<kernel/task/handoff.h>
#include<kernel/time/timer.h>
#include"../../drivers/base/observation-private.h"

static mutex registry_lock=mutex_initiator("device-handoff-registry");
static device_handoff_participant*participants;
static device_handoff_plan*active_plan;
static spinlock mutation_lock=spinlock_initiator;
static unsigned mutations;
static unsigned observers;
static unsigned observe_waiters;
static unsigned capture_pins;
static bool mutation_reserved;
/* A lifecycle mutation was refused while observed or reserved. */
static bool mutation_refused;
static wait_queue observe_wait=wait_queue_initiator("device-observe");

bool device_handoff_reservation_held(void){
	uintn_t flags=spinlock_lock_irqsave(&mutation_lock);
	bool held=mutation_reserved;
	spinlock_unlock_irqrestore(&mutation_lock,flags);
	return held;
}

int device_handoff_mutation_begin(void){
	uintn_t flags=spinlock_lock_irqsave(&mutation_lock);
	int error=mutation_reserved||observers?EBUSY:0;
	if(error)mutation_refused=true;
	if(!error&&mutations==UINT_MAX)error=EOVERFLOW;
	if(!error)mutations++;
	spinlock_unlock_irqrestore(&mutation_lock,flags);
	return error;
}

/* Under mutation_lock: once nothing excludes mutations, report (once)
 * whether one was refused meanwhile. */
static bool refused_locked(void){
	bool refused=mutation_refused&&!observers&&!mutation_reserved;
	if(refused)mutation_refused=false;
	return refused;
}

/* Every end of a capture reservation, failed or rolled back, goes here; the
 * caller kicks the refused probes once it holds no registry lock. */
static bool release_reservation(void){
	uintn_t flags=spinlock_lock_irqsave(&mutation_lock);
	mutation_reserved=false;
	bool refused=refused_locked();
	spinlock_unlock_irqrestore(&mutation_lock,flags);
	return refused;
}

#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
static int(*test_reserved)(void);

void device_handoff_test_capture_hook(int(*reserved)(void)){
	__atomic_store_n(&test_reserved,reserved,__ATOMIC_RELEASE);
}
#endif

void device_handoff_mutation_end(void){
	uintn_t flags=spinlock_lock_irqsave(&mutation_lock);
	PANIC_IF(!mutations,"unbalanced device lifecycle mutation");
	mutations--;
	if(!mutations&&observe_waiters)wait_queue_wake_all(&observe_wait);
	spinlock_unlock_irqrestore(&mutation_lock,flags);
}

int device_observation_begin(void){
	uintn_t flags=spinlock_lock_irqsave(&mutation_lock);
	int error=mutation_reserved||mutations?EBUSY:0;
	if(!error&&observers==UINT_MAX)error=EOVERFLOW;
	if(!error)observers++;
	spinlock_unlock_irqrestore(&mutation_lock,flags);
	return error;
}

int device_observation_begin_timeout(uint64_t timeout_ms){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	uintn_t flags=spinlock_lock_irqsave(&mutation_lock);
	int error;
	for(;;){
		error=mutation_reserved||mutations?EBUSY:0;
		if(!error&&observers==UINT_MAX)error=EOVERFLOW;
		if(!error)observers++;
		/* A captured handoff plan may be freezing this task: never wait on it. */
		if(error!=EBUSY||mutation_reserved)break;
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline)break;
		observe_waiters++;
		(void)sched_handoff_wait_uninterruptible(&observe_wait,&mutation_lock,&flags,deadline-now);
		observe_waiters--;
	}
	spinlock_unlock_irqrestore(&mutation_lock,flags);
	return error;
}

void device_observation_pin(void){
	uintn_t flags=spinlock_lock_irqsave(&mutation_lock);
	PANIC_IF(!observers||capture_pins==UINT_MAX,"device capture pin outside an observation");
	capture_pins++;
	spinlock_unlock_irqrestore(&mutation_lock,flags);
}

void device_observation_unpin(void){
	uintn_t flags=spinlock_lock_irqsave(&mutation_lock);
	PANIC_IF(!capture_pins,"unbalanced device capture pin");
	capture_pins--;
	spinlock_unlock_irqrestore(&mutation_lock,flags);
}

bool device_observation_end(void){
	uintn_t flags=spinlock_lock_irqsave(&mutation_lock);
	PANIC_IF(!observers,"unbalanced device observation");
	observers--;
	bool refused=refused_locked();
	spinlock_unlock_irqrestore(&mutation_lock,flags);
	return refused;
}

static bool valid_participant(const device_handoff_participant*participant){
	if(!participant||!participant->name||!*participant->name||!participant->ops)return false;
	const device_handoff_ops*ops=participant->ops;
	if(!ops->prepare||!ops->drain||!ops->rollback||!ops->release||!ops->stop)return false;
	if(participant->supplier_count>DEVICE_HANDOFF_SUPPLIER_LIMIT)return false;
	if((unsigned)participant->phase>DEVICE_HANDOFF_CLOCK_POWER)return false;
	/* A clock/power checker runs last only while it depends on nobody. */
	if(participant->phase==DEVICE_HANDOFF_CLOCK_POWER&&participant->supplier_count)
		return false;
	return !participant->supplier_count||participant->suppliers;
}

int device_handoff_register(device_handoff_participant*participant){
	if(!valid_participant(participant))return EINVAL;
	mutex_lock_uninterruptible(&registry_lock);
	int error=0;
	if(active_plan)error=EBUSY;
	else if(participant->registered||participant->pins)error=EEXIST;
	else{
		for(size_t i=0;i<participant->supplier_count;i++){
			device_handoff_participant*supplier=participant->suppliers[i];
			bool found=false;
			for(device_handoff_participant*p=participants;p;p=p->registry_next)if(p==supplier)found=true;
			if(supplier==participant)error=ELOOP;
			else if(!found)error=ENODEV;
			/* Nobody may depend on a clock/power checker, or it would not run last. */
			else if(supplier->phase==DEVICE_HANDOFF_CLOCK_POWER)
				error=EINVAL;
		}
		for(device_handoff_participant*p=participants;p;p=p->registry_next){
			if(p==participant||!strcmp(p->name,participant->name)){
				error=EEXIST;
				break;
			}
		}
		if(!error){
			participant->registry_next=participants;
			participants=participant;
			participant->registered=true;
		}
	}
	mutex_unlock(&registry_lock);
	return error;
}

int device_handoff_unregister(device_handoff_participant*participant){
	if(!participant)return EINVAL;
	mutex_lock_uninterruptible(&registry_lock);
	int error=0;
	if(active_plan||participant->pins)error=EBUSY;
	else if(!participant->registered)error=ENOENT;
	else{
		for(device_handoff_participant*p=participants;p;p=p->registry_next){
			for(size_t i=0;i<p->supplier_count;i++)if(p->suppliers[i]==participant)error=EBUSY;
		}
		if(!error){
			device_handoff_participant**at=&participants;
			while(*at&&*at!=participant)at=&(*at)->registry_next;
			if(!*at)error=ENOENT;
			else{
				*at=participant->registry_next;
				participant->registry_next=NULL;
				participant->registered=false;
			}
		}
	}
	mutex_unlock(&registry_lock);
	return error;
}

static int order_participants(device_handoff_plan*plan){
	device_handoff_participant*order[DEVICE_HANDOFF_PARTICIPANT_LIMIT];
	bool selected[DEVICE_HANDOFF_PARTICIPANT_LIMIT]={0};
	for(size_t placed=0;placed<plan->count;placed++){
		size_t next=SIZE_MAX;
		for(size_t i=0;i<plan->count;i++){
			if(selected[i])continue;
			device_handoff_participant*candidate=plan->records[i].participant;
			bool depended_on=false;
			for(size_t j=0;j<plan->count;j++){
				if(selected[j]||j==i)continue;
				device_handoff_participant*consumer=plan->records[j].participant;
				for(size_t k=0;k<consumer->supplier_count;k++)if(consumer->suppliers[k]==candidate)depended_on=true;
			}
			if(depended_on)continue;
			if(next==SIZE_MAX||candidate->phase<plan->records[next].participant->phase)next=i;
		}
		if(next==SIZE_MAX)return ELOOP;
		selected[next]=true;
		order[placed]=plan->records[next].participant;
	}
	for(size_t i=0;i<plan->count;i++)plan->records[i].participant=order[i];
	return 0;
}

int device_handoff_capture(device_handoff_plan*plan){
	mutex_lock_uninterruptible(&registry_lock);
	int error=active_plan?EBUSY:0;
	uintn_t flags=spinlock_lock_irqsave(&mutation_lock);
	bool reserved=false;
	if(!error){
		if(mutations||observers||capture_pins||mutation_reserved)error=EBUSY;
		else reserved=mutation_reserved=true;
	}
	spinlock_unlock_irqrestore(&mutation_lock,flags);
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
	int(*hook)(void)=__atomic_load_n(&test_reserved,__ATOMIC_ACQUIRE);
	if(!error&&hook)error=hook();
#endif
	for(device_handoff_participant*p=participants;!error&&p;p=p->registry_next){
		if(!valid_participant(p))error=EINVAL;
		else if(plan->count==DEVICE_HANDOFF_PARTICIPANT_LIMIT)error=E2BIG;
		else plan->records[plan->count++].participant=p;
	}
	for(size_t i=0;!error&&i<plan->count;i++){
		device_handoff_participant*p=plan->records[i].participant;
		for(size_t k=0;k<p->supplier_count;k++){
			device_handoff_participant*supplier=p->suppliers[k];
			bool present=false;
			for(size_t j=0;j<plan->count;j++)if(plan->records[j].participant==supplier)present=true;
			if(!present)error=ENODEV;
			else if(supplier==p)error=ELOOP;
		}
	}
	if(!error)error=order_participants(plan);
	if(!error){
		for(size_t i=0;i<plan->count;i++)plan->records[i].participant->pins++;
		active_plan=plan;
		plan->claimed=true;
	}
	bool refused=error&&reserved&&release_reservation();
	mutex_unlock(&registry_lock);
	if(refused)device_schedule_deferred_probe();
	return error;
}

void device_handoff_unclaim(device_handoff_plan*plan){
	bool refused=false;
	mutex_lock_uninterruptible(&registry_lock);
	if(plan->claimed){
		for(size_t i=0;i<plan->count;i++)plan->records[i].participant->pins--;
		if(active_plan==plan)active_plan=NULL;
		plan->claimed=false;
		refused=release_reservation();
	}
	mutex_unlock(&registry_lock);
	/* A rolled back capture: retry the probes it refused. */
	if(refused)device_schedule_deferred_probe();
}
