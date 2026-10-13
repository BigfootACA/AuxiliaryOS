/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic LED class and software trigger support. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/interaction/led.h>

#define LED_TIMER_DEFAULT_MS 500U
#define LED_HEARTBEAT_PULSE_MS 70U
#define LED_HEARTBEAT_PAUSE_MS 790U

static spinlock led_devices_lock=spinlock_initiator;
static led_device*led_devices;

const char*led_trigger_name(led_trigger trigger){
	switch(trigger){
		case LED_TRIGGER_NONE:return "none";
		case LED_TRIGGER_DEFAULT_ON:return "default-on";
		case LED_TRIGGER_TIMER:return "timer";
		case LED_TRIGGER_HEARTBEAT:return "heartbeat";
		default:return NULL;
	}
}

int led_trigger_from_name(const char*name,led_trigger*trigger){
	if(unlikely(!name||!trigger))return EINVAL;
	if(!strcmp(name,"none"))*trigger=LED_TRIGGER_NONE;
	else if(!strcmp(name,"default-on"))*trigger=LED_TRIGGER_DEFAULT_ON;
	else if(!strcmp(name,"timer"))*trigger=LED_TRIGGER_TIMER;
	else if(!strcmp(name,"heartbeat"))*trigger=LED_TRIGGER_HEARTBEAT;
	else return ENOTSUP;
	return 0;
}

static bool led_worker_should_stop(led_device*led){
	return __atomic_load_n(&led->worker_stop,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&led->registered,__ATOMIC_ACQUIRE);
}

static int led_worker_set(led_device*led,bool on){
	if(led_worker_should_stop(led))return ECANCELED;
	return led_set_brightness(led,on?led->max_brightness:0);
}

static int led_trigger_worker(void*arg){
	led_device*led=arg;
	led_trigger trigger;
	unsigned delay_on,delay_off;
	if(unlikely(!led))return EINVAL;
	while(!led_worker_should_stop(led)){
		trigger=__atomic_load_n(&led->trigger,__ATOMIC_ACQUIRE);
		delay_on=led->delay_on_ms?:LED_TIMER_DEFAULT_MS;
		delay_off=led->delay_off_ms?:LED_TIMER_DEFAULT_MS;
		if(trigger==LED_TRIGGER_TIMER){
			if(led_worker_set(led,true))break;
			task_msleep(delay_on);
			if(led_worker_set(led,false))break;
			task_msleep(delay_off);
		}else if(trigger==LED_TRIGGER_HEARTBEAT){
			if(led_worker_set(led,true))break;
			task_msleep(LED_HEARTBEAT_PULSE_MS);
			if(led_worker_set(led,false))break;
			task_msleep(LED_HEARTBEAT_PULSE_MS);
			if(led_worker_set(led,true))break;
			task_msleep(LED_HEARTBEAT_PULSE_MS);
			if(led_worker_set(led,false))break;
			task_msleep(LED_HEARTBEAT_PAUSE_MS);
		}else break;
	}
	return 0;
}

static void led_stop_worker(led_device*led){
	task*worker;
	if(!led)return;
	__atomic_store_n(&led->worker_stop,true,__ATOMIC_RELEASE);
	worker=led->worker;
	if(!worker)return;
	(void)task_wake(worker);
	(void)task_join(worker,NULL);
	led->worker=NULL;
}

static int led_start_worker(led_device*led){
	task*worker;
	int r;
	if(unlikely(!led))return EINVAL;
	__atomic_store_n(&led->worker_stop,false,__ATOMIC_RELEASE);
	worker=task_create_kernel_ex(led->name,led_trigger_worker,led,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return errno?:ENOMEM;
	led->worker=worker;
	if(unlikely((r=task_start(worker))!=0)){
		led->worker=NULL;
		task_free(worker);
		return r;
	}
	return 0;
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
	mutex_init(&led->lock,led->name);
	led->worker=NULL,led->worker_stop=false,led->unregistering=false;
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
	return 0;
}

int led_device_unregister(led_device*led){
	led_device**at;
	if(unlikely(!led))return EINVAL;
	spinlock_lock(&led_devices_lock);
	for(at=&led_devices;*at&&*at!=led;at=&(*at)->next);
	if(!*at||!led->registered){
		spinlock_unlock(&led_devices_lock);
		return ENOENT;
	}
	led->unregistering=true;
	spinlock_unlock(&led_devices_lock);
	led_stop_worker(led);
	spinlock_lock(&led_devices_lock);
	for(at=&led_devices;*at&&*at!=led;at=&(*at)->next);
	if(*at)*at=led->next;
	led->next=NULL;
	__atomic_store_n(&led->registered,false,__ATOMIC_RELEASE);
	led->unregistering=false;
	spinlock_unlock(&led_devices_lock);
	return 0;
}

led_device*led_find_device(const char*name){
	led_device*led;
	if(unlikely(!name))return NULL;
	spinlock_lock(&led_devices_lock);
	for(led=led_devices;led&&strcmp(led->name,name);led=led->next);
	if(led&&led->unregistering)led=NULL;
	spinlock_unlock(&led_devices_lock);
	return led;
}

int led_set_brightness(led_device*led,unsigned brightness){
	int r;
	if(unlikely(!led||brightness>led->max_brightness))return EINVAL;
	if(unlikely((r=mutex_lock(&led->lock))!=0))return r;
	if(!led->registered||led->unregistering)r=ENODEV;
	else if(led->flash_strobing)r=EBUSY;
	else{
		r=led->ops->set_brightness(led,brightness);
		if(!r)led->brightness=brightness;
	}
	mutex_unlock(&led->lock);
	return r;
}

int led_get_brightness(led_device*led,unsigned*brightness){
	unsigned value;
	int r;
	if(unlikely(!led||!brightness))return EINVAL;
	if(unlikely((r=mutex_lock(&led->lock))!=0))return r;
	if(!led->registered||led->unregistering)r=ENODEV;
	else if(led->ops->get_brightness){
		r=led->ops->get_brightness(led,&value);
		if(!r){
			value=MIN(value,led->max_brightness);
			led->brightness=value,*brightness=value;
		}
	}else *brightness=led->brightness,r=0;
	mutex_unlock(&led->lock);
	return r;
}

int led_set_trigger(led_device*led,led_trigger trigger){
	led_trigger old;
	int r=0;
	if(unlikely(!led||!led_trigger_name(trigger)))return EINVAL;
	if(!__atomic_load_n(&led->registered,__ATOMIC_ACQUIRE))return ENODEV;
	old=__atomic_load_n(&led->trigger,__ATOMIC_ACQUIRE);
	if(old==trigger)return 0;
	led_stop_worker(led);
	__atomic_store_n(&led->trigger,trigger,__ATOMIC_RELEASE);
	if(trigger==LED_TRIGGER_DEFAULT_ON)
		r=led_set_brightness(led,led->max_brightness);
	else if(trigger==LED_TRIGGER_TIMER||trigger==LED_TRIGGER_HEARTBEAT)
		r=led_start_worker(led);
	if(r)__atomic_store_n(&led->trigger,LED_TRIGGER_NONE,__ATOMIC_RELEASE);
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
