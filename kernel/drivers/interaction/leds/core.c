/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic LED class and software trigger support. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/system-state.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/interaction/led.h>

#define LED_TIMER_DEFAULT_MS 500U
#define LED_BLINK_MAX_MS 10000U
#define LED_HEARTBEAT_PULSE_MS 70U
#define LED_HEARTBEAT_PAUSE_MS 790U

/*
 * Every operation that changes an LED's set state holds led_trigger_lock,
 * then the LED's own lock, and sends its one Changed snapshot before it
 * lets led_trigger_lock go: changes are totally ordered and their
 * snapshots go out in sequence order. A blink step takes only the LED's
 * lock and sends nothing.
 */
static spinlock led_devices_lock=spinlock_initiator;
static led_device*led_devices;
static mutex led_trigger_lock=mutex_initiator("led-trigger");
static mutex led_queue_lock=mutex_initiator("led-recovery-queue");
static workqueue*led_recovery_wq;
led_test_hooks*led_test_hooks_active;

const char*led_trigger_name(led_trigger trigger){
	switch(trigger){
		case LED_TRIGGER_NONE:return "none";
		case LED_TRIGGER_DEFAULT_ON:return "default-on";
		case LED_TRIGGER_TIMER:return "timer";
		case LED_TRIGGER_HEARTBEAT:return "heartbeat";
		case LED_TRIGGER_PATTERN:return "pattern";
		default:return NULL;
	}
}

int led_trigger_from_name(const char*name,led_trigger*trigger){
	if(unlikely(!name||!trigger))return EINVAL;
	if(!strcmp(name,"none"))*trigger=LED_TRIGGER_NONE;
	else if(!strcmp(name,"default-on"))*trigger=LED_TRIGGER_DEFAULT_ON;
	else if(!strcmp(name,"timer"))*trigger=LED_TRIGGER_TIMER;
	else if(!strcmp(name,"heartbeat"))*trigger=LED_TRIGGER_HEARTBEAT;
	else if(!strcmp(name,"pattern"))*trigger=LED_TRIGGER_PATTERN;
	else return ENOTSUP;
	return 0;
}

static led_test_hooks*led_hooks(void){
	return __atomic_load_n(&led_test_hooks_active,__ATOMIC_ACQUIRE);
}

static bool led_blinking(led_trigger trigger){
	return trigger==LED_TRIGGER_TIMER||trigger==LED_TRIGGER_HEARTBEAT;
}

/* A trigger change, counted in the generation a failed step's recovery checks. */
static void led_trigger_store(led_device*led,led_trigger trigger){
	if(__atomic_exchange_n(&led->trigger,trigger,__ATOMIC_ACQ_REL)!=trigger)
		__atomic_add_fetch(&led->trigger_generation,1,__ATOMIC_ACQ_REL);
}

/* ENODEV for an LED gone or going, EBUSY while a strobe holds it; led->lock held. */
static int led_refused(led_device*led,bool strobe){
	if(!__atomic_load_n(&led->registered,__ATOMIC_ACQUIRE)||led->unregistering||
		__atomic_load_n(&led->teardown,__ATOMIC_ACQUIRE))return ENODEV;
	if(strobe&&led->flash_strobing)return EBUSY;
	return 0;
}

static void led_pattern_drop(led_device*led){
	free(led->pattern);
	led->pattern=NULL;
	led->pattern_count=0;
	led->pattern_repeat=0;
}

/*
 * The output is unknown after a failed write: trigger none and one forced
 * off, recording 0, or the fault when that fails too. Both locks held, the
 * worker stopped; the caller sends the one Changed.
 */
static void led_unknown_output(led_device*led){
	__atomic_store_n(&led->worker_stop,true,__ATOMIC_RELEASE);
	led_trigger_store(led,LED_TRIGGER_NONE);
	led_pattern_drop(led);
	if(!led->ops->set_brightness(led,0)){
		led->brightness=0;
		led->fault=false;
	}else led->fault=true;
}

/* Copy, number and send the set state; led_trigger_lock held, led->lock not. */
static void led_changed(led_device*led){
	led_snapshot snapshot;
	mutex_lock_uninterruptible(&led->lock);
	snapshot=(led_snapshot){
		.sequence=__atomic_add_fetch(&led->sequence,1,__ATOMIC_ACQ_REL),
		.monotonic_ns=system_sample_ns(),
		.brightness=led->brightness,
		.fault=led->fault,
		.trigger=led->trigger,
		.pattern_generation=led->pattern_generation,
	};
	led_get_blink(led,&snapshot.delay_on_ms,&snapshot.delay_off_ms);
	if(snapshot.trigger==LED_TRIGGER_PATTERN){
		snapshot.pattern=led->pattern;
		snapshot.pattern_count=led->pattern_count;
		snapshot.pattern_repeat=led->pattern_repeat;
	}
	mutex_unlock(&led->lock);
	led_ipcbus_changed(led,&snapshot);
}

static bool led_worker_should_stop(led_device*led){
	return __atomic_load_n(&led->worker_stop,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&led->registered,__ATOMIC_ACQUIRE);
}

/*
 * One step of a blinking trigger: the output set as the step says, and the
 * next step queued for when this one is over. A timer trigger is on, off;
 * a heartbeat is on, off, on, then off for longer. The set brightness is
 * left alone. A step that cannot write stops, and queues the recovery that
 * ends its trigger.
 */
static void led_blink(work_struct*work){
	led_device*led=container_of(to_delayed_work(work),led_device,blink);
	led_trigger trigger=__atomic_load_n(&led->trigger,__ATOMIC_ACQUIRE);
	uint64_t generation=__atomic_load_n(&led->trigger_generation,__ATOMIC_ACQUIRE);
	unsigned step=__atomic_load_n(&led->blink_step,__ATOMIC_ACQUIRE),delay,on,off;
	bool queue=false;
	int r=0;
	if(trigger==LED_TRIGGER_TIMER){
		step%=2;
		led_get_blink(led,&on,&off);
		delay=step?off:on;
	}else if(trigger==LED_TRIGGER_HEARTBEAT){
		step%=4;
		delay=step==3?LED_HEARTBEAT_PAUSE_MS:LED_HEARTBEAT_PULSE_MS;
	}else return;
	if(led_worker_should_stop(led))return;
	mutex_lock_uninterruptible(&led->lock);
	if(led_worker_should_stop(led)){
		mutex_unlock(&led->lock);
		return;
	}
	// on at the even steps; a strobe owns the output meanwhile
	if(!led->flash_strobing)r=led->ops->set_brightness(led,!(step%2)?led->max_brightness:0);
	if(r&&!__atomic_load_n(&led->teardown,__ATOMIC_ACQUIRE)){
		led->recovery_generation=generation;
		led->recovery_trigger=trigger;
		queue=true;
	}
	mutex_unlock(&led->lock);
	if(r){
		if(queue)(void)queue_work(__atomic_load_n(&led_recovery_wq,__ATOMIC_ACQUIRE)?:system_wq,&led->recovery);
		return;
	}
	__atomic_store_n(&led->blink_step,step+1,__ATOMIC_RELEASE);
	(void)schedule_delayed_work(&led->blink,delay);
}

/*
 * Outside the blink work, which trigger changes cancel synchronously under
 * led_trigger_lock: end the trigger of a worker whose step failed, unless
 * a trigger change or a worker restart came first, or the LED is going.
 */
static void led_recover(work_struct*work){
	led_device*led=container_of(work,led_device,recovery);
	led_test_hooks*hooks=led_hooks();
	bool act;
	if(__atomic_load_n(&led->teardown,__ATOMIC_ACQUIRE))return;
	if(hooks&&hooks->recovery_begin)hooks->recovery_begin(led);
	mutex_lock_uninterruptible(&led_trigger_lock);
	mutex_lock_uninterruptible(&led->lock);
	act=!led_refused(led,false)&&led->trigger==led->recovery_trigger&&
		__atomic_load_n(&led->trigger_generation,__ATOMIC_ACQUIRE)==led->recovery_generation&&
		!delayed_work_pending(&led->blink);
	if(act)led_unknown_output(led);
	mutex_unlock(&led->lock);
	if(act)led_changed(led);
	mutex_unlock(&led_trigger_lock);
}

static void led_stop_worker(led_device*led){
	if(!led)return;
	__atomic_store_n(&led->worker_stop,true,__ATOMIC_RELEASE);
	(void)cancel_delayed_work_sync(&led->blink);
}

/* Start the worker of the trigger now set, at step 0; led_trigger_lock held. */
static int led_start_worker(led_device*led){
	led_test_hooks*hooks=led_hooks();
	int r;
	if(unlikely(!led))return EINVAL;
	if(hooks&&hooks->worker_start&&(r=hooks->worker_start(led)))return r;
	__atomic_add_fetch(&led->trigger_generation,1,__ATOMIC_ACQ_REL);
	__atomic_store_n(&led->blink_step,0,__ATOMIC_RELEASE);
	__atomic_store_n(&led->worker_stop,false,__ATOMIC_RELEASE);
	(void)schedule_delayed_work(&led->blink,0);
	return 0;
}

/*
 * Restart the worker of the trigger still set, after a failed change. One
 * that will not restart leaves no stopped blinker: trigger none, the
 * unknown-output rule and its Changed, the first error or the restart's.
 * led_trigger_lock held, led->lock not.
 */
static int led_restart(led_device*led,int first){
	int r=led_start_worker(led);
	if(!r)return first;
	mutex_lock_uninterruptible(&led->lock);
	led_unknown_output(led);
	mutex_unlock(&led->lock);
	led_changed(led);
	return first?:r;
}

/*
 * Stop a blinking trigger's worker for a change, with led->lock released
 * (a step takes it), and take led->lock again; led_trigger_lock held.
 */
static void led_stop_for_change(led_device*led,led_trigger old){
	led_test_hooks*hooks;
	if(led_blinking(old)){
		led_stop_worker(led);
		if((hooks=led_hooks())&&hooks->after_stop)hooks->after_stop(led);
	}
	mutex_lock_uninterruptible(&led->lock);
}

/*
 * An ordered queue, so a recovery waiting on led_trigger_lock holds back
 * the others; without one, recoveries go to system_wq and an LED still
 * registers.
 */
static void led_recovery_queue_prepare(void){
	workqueue*wq;
	mutex_lock_uninterruptible(&led_queue_lock);
	if(!led_recovery_wq&&(wq=alloc_ordered_workqueue("led-recovery",0)))
		__atomic_store_n(&led_recovery_wq,wq,__ATOMIC_RELEASE);
	mutex_unlock(&led_queue_lock);
}

int led_device_register(led_device*led){
	led_device*it;
	bool invalid=!led||!led->name||!led->name[0]||!led->dev||!led->ops;
	if(!invalid)invalid=!led->ops->set_brightness||!led->max_brightness||led->brightness>led->max_brightness;
	if(unlikely(invalid))return EINVAL;
	if(led->flash_ops){
		invalid=!led->flash_ops->set_flash_brightness||!led->flash_ops->set_flash_timeout||!led->flash_ops->set_strobe;
		if(!invalid)invalid=!led->flash_brightness_max_ua||!led->flash_timeout_max_us;
		if(!invalid)invalid=led->flash_brightness_ua>led->flash_brightness_max_ua||led->flash_timeout_us>led->flash_timeout_max_us;
		if(unlikely(invalid))return EINVAL;
	}
	if(__atomic_load_n(&led->registered,__ATOMIC_ACQUIRE))return EEXIST;
	led_recovery_queue_prepare();
	mutex_init(&led->lock,led->name);
	INIT_DELAYED_WORK(&led->blink,led_blink);
	INIT_WORK(&led->recovery,led_recover);
	led->worker_stop=false,led->unregistering=false;
	led->teardown=false,led->fault=false;
	spinlock_lock(&led_devices_lock);
	for(it=led_devices;it;it=it->next)
		if(it==led||!strcmp(it->name,led->name))break;
	if(it||led->registered){
		spinlock_unlock(&led_devices_lock);
		return EEXIST;
	}
	led->next=led_devices,led_devices=led;
	__atomic_store_n(&led->registered,true,__ATOMIC_RELEASE);
	spinlock_unlock(&led_devices_lock);
	led_ipcbus_register(led);
	return 0;
}

/*
 * Withdraw the object, mark the teardown, stop the worker and cancel a
 * recovery, all before led_trigger_lock: a bus handler or a recovery
 * waiting on the locks finishes first. Then turn the LED off. A failure
 * there leaves it registered and working, in a defined state, published
 * again with one Changed.
 */
int led_device_unregister(led_device*led){
	led_device**at;
	led_trigger old;
	int r=0;
	if(unlikely(!led))return EINVAL;
	if(!__atomic_load_n(&led->registered,__ATOMIC_ACQUIRE))return ENOENT;
	led_ipcbus_unregister(led);
	__atomic_store_n(&led->teardown,true,__ATOMIC_RELEASE);
	led_stop_worker(led);
	(void)cancel_work_sync(&led->recovery);
	mutex_lock_uninterruptible(&led_trigger_lock);
	mutex_lock_uninterruptible(&led->lock);
	if(!led->registered||led->unregistering){
		mutex_unlock(&led->lock);
		mutex_unlock(&led_trigger_lock);
		return ENOENT;
	}
	led->unregistering=true;
	old=led->trigger;
	mutex_unlock(&led->lock);
	// a rollback between the first stop and the lock may have restarted it
	led_stop_worker(led);
	mutex_lock_uninterruptible(&led->lock);
	if(old==LED_TRIGGER_PATTERN&&led->ops->pattern_clear)r=led->ops->pattern_clear(led);
	if(!r&&led->flash_ops&&!(r=led->flash_ops->set_strobe(led,false)))
		led->flash_strobing=false;	// off now, whatever the brightness write below does
	if(!r)r=led->ops->set_brightness(led,0);
	if(r){
		led_unknown_output(led);
		led->unregistering=false;
		mutex_unlock(&led->lock);
		__atomic_store_n(&led->teardown,false,__ATOMIC_RELEASE);
		led_ipcbus_register(led);
		led_changed(led);
		mutex_unlock(&led_trigger_lock);
		return r;
	}
	led_trigger_store(led,LED_TRIGGER_NONE);
	led_pattern_drop(led);
	led->brightness=0;
	led->fault=false;
	led->flash_strobing=false;
	spinlock_lock(&led_devices_lock);
	for(at=&led_devices;*at&&*at!=led;at=&(*at)->next);
	if(*at)*at=led->next;
	led->next=NULL;
	__atomic_store_n(&led->registered,false,__ATOMIC_RELEASE);
	led->unregistering=false;
	spinlock_unlock(&led_devices_lock);
	mutex_unlock(&led->lock);
	mutex_unlock(&led_trigger_lock);
	return 0;
}

led_device*led_find_device(const char*name){
	led_device*led;
	if(unlikely(!name))return NULL;
	spinlock_lock(&led_devices_lock);
	for(led=led_devices;led&&strcmp(led->name,name);led=led->next);
	if(led&&(led->unregistering||__atomic_load_n(&led->teardown,__ATOMIC_ACQUIRE)))led=NULL;
	spinlock_unlock(&led_devices_lock);
	return led;
}

/*
 * A brightness from a caller: the trigger stopped, a pattern cleared, the
 * value applied, trigger none. A failed write is not assumed harmless: the
 * old worker drives the output again, or the previous brightness is
 * reapplied, or the unknown-output rule applies.
 */
static int led_brightness_change(led_device*led,unsigned brightness){
	led_trigger old;
	int r;
	if(unlikely(!led||brightness>led->max_brightness))return EINVAL;
	if(unlikely((r=mutex_lock(&led_trigger_lock))!=0))return r;
	mutex_lock_uninterruptible(&led->lock);
	if((r=led_refused(led,true))){
		mutex_unlock(&led->lock);
		mutex_unlock(&led_trigger_lock);
		return r;
	}
	old=led->trigger;
	mutex_unlock(&led->lock);
	led_stop_for_change(led,old);
	if((r=led_refused(led,true))){
		mutex_unlock(&led->lock);
		if(led_blinking(old))r=led_restart(led,r);
		mutex_unlock(&led_trigger_lock);
		return r;
	}
	if(old==LED_TRIGGER_PATTERN&&led->ops->pattern_clear&&(r=led->ops->pattern_clear(led)))goto unknown;
	if(!(r=led->ops->set_brightness(led,brightness))){
		led_trigger_store(led,LED_TRIGGER_NONE);
		led_pattern_drop(led);
		led->brightness=brightness;
		led->fault=false;
		mutex_unlock(&led->lock);
		led_changed(led);
		mutex_unlock(&led_trigger_lock);
		return 0;
	}
	if(led_blinking(old)){
		mutex_unlock(&led->lock);
		r=led_restart(led,r);
		mutex_unlock(&led_trigger_lock);
		return r;
	}
	if(old!=LED_TRIGGER_PATTERN&&!led->fault&&!led->ops->set_brightness(led,led->brightness)){
		mutex_unlock(&led->lock);
		mutex_unlock(&led_trigger_lock);
		return r;
	}
unknown:
	led_unknown_output(led);
	mutex_unlock(&led->lock);
	led_changed(led);
	mutex_unlock(&led_trigger_lock);
	return r;
}

int led_set_brightness(led_device*led,unsigned brightness){
	return led_brightness_change(led,brightness);
}

int led_set_brightness_manual(led_device*led,unsigned brightness){
	return led_brightness_change(led,brightness);
}

/* Both delays 1 to 10000 ms; a running timer restarts at step 0 with them. */
int led_set_blink(led_device*led,unsigned on_ms,unsigned off_ms){
	led_trigger trigger;
	int r;
	if(unlikely(!led||!on_ms||!off_ms||on_ms>LED_BLINK_MAX_MS||off_ms>LED_BLINK_MAX_MS))return EINVAL;
	if(unlikely((r=mutex_lock(&led_trigger_lock))!=0))return r;
	mutex_lock_uninterruptible(&led->lock);
	if((r=led_refused(led,false))){
		mutex_unlock(&led->lock);
		mutex_unlock(&led_trigger_lock);
		return r;
	}
	__atomic_store_n(&led->delay_on_ms,on_ms,__ATOMIC_RELEASE);
	__atomic_store_n(&led->delay_off_ms,off_ms,__ATOMIC_RELEASE);
	trigger=led->trigger;
	mutex_unlock(&led->lock);
	if(trigger==LED_TRIGGER_TIMER){
		led_stop_worker(led);
		if((r=led_restart(led,0))){
			mutex_unlock(&led_trigger_lock);
			return r;
		}
	}
	led_changed(led);
	mutex_unlock(&led_trigger_lock);
	return 0;
}

void led_get_blink(led_device*led,unsigned*on_ms,unsigned*off_ms){
	unsigned on=0,off=0;
	if(led){
		on=__atomic_load_n(&led->delay_on_ms,__ATOMIC_ACQUIRE);
		off=__atomic_load_n(&led->delay_off_ms,__ATOMIC_ACQUIRE);
	}
	if(on_ms)*on_ms=on?:LED_TIMER_DEFAULT_MS;
	if(off_ms)*off_ms=off?:LED_TIMER_DEFAULT_MS;
}

/* The device's limits; max_steps 0 when it has none or cannot pattern. */
int led_get_pattern_limits(led_device*led,led_pattern_limits*limits){
	int r=0;
	if(unlikely(!led||!limits))return EINVAL;
	*limits=(led_pattern_limits){0};
	if(led->ops->pattern_limits&&led->ops->pattern_set&&led->ops->pattern_clear&&
		(r=led->ops->pattern_limits(led,limits))!=0)
		*limits=(led_pattern_limits){0};
	return r;
}

/* The set brightness, never read back from the driver; ENODATA while faulted. */
int led_get_brightness(led_device*led,unsigned*brightness){
	int r=0;
	if(unlikely(!led||!brightness))return EINVAL;
	if(unlikely((r=mutex_lock(&led->lock))!=0))return r;
	if(!led->registered||led->unregistering)r=ENODEV;
	else if(led->fault)r=ENODATA;
	else *brightness=led->brightness;
	mutex_unlock(&led->lock);
	return r;
}

/*
 * A hardware pattern, in pairs. A failed pattern_set may have overwritten
 * part of the hardware: a blinking trigger's worker restarts, none or
 * default-on is cleared and reapplied, anything else is the partial state.
 */
int led_set_pattern(led_device*led,const led_pattern*pattern,unsigned count,int repeat){
	led_pattern_limits limits;
	led_pattern*copy;
	led_trigger old;
	int r;
	if(!led||!pattern||!count||!led->ops->pattern_set||!led->ops->pattern_clear)return ENOTSUP;
	if(led_get_pattern_limits(led,&limits)||!limits.max_steps)return ENOTSUP;
	if(repeat!=1&&repeat!=-1)return EINVAL;
	for(unsigned i=0;i<count;i++)if(pattern[i].brightness>led->max_brightness)return ERANGE;
	if(!(copy=malloc(count*sizeof(*copy))))return ENOMEM;
	memcpy(copy,pattern,count*sizeof(*copy));
	if((r=mutex_lock(&led_trigger_lock))!=0){
		free(copy);
		return r;
	}
	mutex_lock_uninterruptible(&led->lock);
	if((r=led_refused(led,true))){
		mutex_unlock(&led->lock);
		mutex_unlock(&led_trigger_lock);
		free(copy);
		return r;
	}
	old=led->trigger;
	mutex_unlock(&led->lock);
	led_stop_for_change(led,old);
	if((r=led_refused(led,true))){
		mutex_unlock(&led->lock);
		if(led_blinking(old))r=led_restart(led,r);
		mutex_unlock(&led_trigger_lock);
		free(copy);
		return r;
	}
	if(!(r=led->ops->pattern_set(led,pattern,count,repeat))){
		led_trigger_store(led,LED_TRIGGER_PATTERN);
		led_pattern_drop(led);
		led->pattern=copy;
		led->pattern_count=count;
		led->pattern_repeat=repeat;
		__atomic_add_fetch(&led->pattern_generation,1,__ATOMIC_ACQ_REL);
		led->fault=false;
		mutex_unlock(&led->lock);
		led_changed(led);
		mutex_unlock(&led_trigger_lock);
		return 0;
	}
	free(copy);
	if(led_blinking(old)){
		mutex_unlock(&led->lock);
		r=led_restart(led,r);
		mutex_unlock(&led_trigger_lock);
		return r;
	}
	if(old!=LED_TRIGGER_PATTERN&&!led->fault&&!led->ops->pattern_clear(led)&&
		!led->ops->set_brightness(led,led->brightness)){
		mutex_unlock(&led->lock);
		mutex_unlock(&led_trigger_lock);
		return r;
	}
	led_unknown_output(led);
	mutex_unlock(&led->lock);
	led_changed(led);
	mutex_unlock(&led_trigger_lock);
	return r;
}

/*
 * A software trigger. Leaving a pattern clears it; entering default-on
 * writes the maximum through the internal setter; entering timer or
 * heartbeat starts the worker. Failures restore the old trigger where its
 * output survives, and take the unknown-output rule where it does not.
 */
int led_set_trigger(led_device*led,led_trigger trigger){
	led_trigger old;
	bool strobe;
	int r=0;
	if(unlikely(!led||!led_trigger_name(trigger)))return EINVAL;
	if(trigger==LED_TRIGGER_PATTERN){
		if(!led->default_pattern||!led->default_pattern_length)return ENOTSUP;
		return led_set_pattern(led,led->default_pattern,led->default_pattern_length,led->default_pattern_repeat);
	}
	strobe=trigger!=LED_TRIGGER_NONE;
	if(unlikely((r=mutex_lock(&led_trigger_lock))!=0))return r;
	mutex_lock_uninterruptible(&led->lock);
	if((r=led_refused(led,strobe))){
		mutex_unlock(&led->lock);
		mutex_unlock(&led_trigger_lock);
		return r;
	}
	old=led->trigger;
	mutex_unlock(&led->lock);
	if(old==trigger){
		led_changed(led);
		mutex_unlock(&led_trigger_lock);
		return 0;
	}
	led_stop_for_change(led,old);
	if((r=led_refused(led,strobe))){
		mutex_unlock(&led->lock);
		if(led_blinking(old))r=led_restart(led,r);
		mutex_unlock(&led_trigger_lock);
		return r;
	}
	if(old==LED_TRIGGER_PATTERN&&led->ops->pattern_clear){
		if((r=led->ops->pattern_clear(led)))goto unknown;
		led_pattern_drop(led);
	}
	if(trigger==LED_TRIGGER_DEFAULT_ON){
		if(!(r=led->ops->set_brightness(led,led->max_brightness))){
			led_trigger_store(led,trigger);
			led_pattern_drop(led);
			led->brightness=led->max_brightness;
			led->fault=false;
			goto changed;
		}
		if(old==LED_TRIGGER_PATTERN)goto unknown;
		if(led_blinking(old))goto restart;
		if(!led->fault&&!led->ops->set_brightness(led,led->brightness))goto unlock;
		goto unknown;
	}
	led_trigger_store(led,trigger);
	if(led_blinking(trigger)&&(r=led_start_worker(led))){
		// the new worker never ran: nothing it would have driven changed
		if(old==LED_TRIGGER_PATTERN)goto unknown;
		led_trigger_store(led,old);
		if(led_blinking(old))goto restart;
		goto unlock;
	}
	led_pattern_drop(led);
changed:
	mutex_unlock(&led->lock);
	led_changed(led);
	mutex_unlock(&led_trigger_lock);
	return 0;
restart:
	mutex_unlock(&led->lock);
	r=led_restart(led,r);
	mutex_unlock(&led_trigger_lock);
	return r;
unlock:
	mutex_unlock(&led->lock);
	mutex_unlock(&led_trigger_lock);
	return r;
unknown:
	led_unknown_output(led);
	mutex_unlock(&led->lock);
	led_changed(led);
	mutex_unlock(&led_trigger_lock);
	return r;
}

led_trigger led_get_trigger(led_device*led){
	if(led)return __atomic_load_n(&led->trigger,__ATOMIC_ACQUIRE);
	return LED_TRIGGER_NONE;
}

int led_flash_set_brightness(led_device*led,unsigned microamp){
	int r;
	if(unlikely(!led||!led->flash_ops||microamp>led->flash_brightness_max_ua))return EINVAL;
	if(unlikely((r=mutex_lock(&led->lock))!=0))return r;
	if(!led->registered||led->unregistering)r=ENODEV;
	else if(led->flash_strobing)r=EBUSY;
	else if((r=led->flash_ops->set_flash_brightness(led,microamp))==0)
		led->flash_brightness_ua=microamp;
	mutex_unlock(&led->lock);
	return r;
}

int led_flash_set_timeout(led_device*led,unsigned microseconds){
	int r;
	if(unlikely(!led||!led->flash_ops||!microseconds||microseconds>led->flash_timeout_max_us))return EINVAL;
	if(unlikely((r=mutex_lock(&led->lock))!=0))return r;
	if(!led->registered||led->unregistering)r=ENODEV;
	else if(led->flash_strobing)r=EBUSY;
	else if((r=led->flash_ops->set_flash_timeout(led,microseconds))==0)
		led->flash_timeout_us=microseconds;
	mutex_unlock(&led->lock);
	return r;
}

int led_flash_strobe_set(led_device*led,bool enable){
	int r;
	if(unlikely(!led||!led->flash_ops))return EINVAL;
	if(unlikely((r=mutex_lock(&led->lock))!=0))return r;
	if(!led->registered||led->unregistering)r=ENODEV;
	else if(enable==led->flash_strobing)r=0;
	else if((r=led->flash_ops->set_strobe(led,enable))==0)
		led->flash_strobing=enable;
	mutex_unlock(&led->lock);
	return r;
}

int led_flash_strobe_get(led_device*led,bool*enable){
	int r;
	if(unlikely(!led||!enable||!led->flash_ops))return EINVAL;
	if(unlikely((r=mutex_lock(&led->lock))!=0))return r;
	if(!led->registered||led->unregistering)r=ENODEV;
	else if(led->flash_ops->get_strobe){
		r=led->flash_ops->get_strobe(led,enable);
		if(!r)led->flash_strobing=*enable;
	}else *enable=led->flash_strobing,r=0;
	mutex_unlock(&led->lock);
	return r;
}

int led_flash_fault_get(led_device*led,unsigned*fault){
	int r;
	if(unlikely(!led||!fault||!led->flash_ops||!led->flash_ops->get_fault))return EINVAL;
	if(unlikely((r=mutex_lock(&led->lock))!=0))return r;
	if(!led->registered||led->unregistering)r=ENODEV;
	else r=led->flash_ops->get_fault(led,fault);
	mutex_unlock(&led->lock);
	return r;
}
