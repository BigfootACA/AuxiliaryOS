/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* PWM fan and thermal cooling device, based on Linux pwm-fan.c. */

#define TAG "pwm-fan"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/connections/pwm.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/power/regulator.h>
#include<kernel/core/reboot.h>
#include<kernel/sensors/thermal.h>
#include"pwm-fan.h"

#define PWM_FAN_MAX_PWM 255U
#define PWM_FAN_DEFAULT_PPR 2U
#define PWM_FAN_DEFAULT_START_US 250000U
#define PWM_FAN_TACH_PERIOD_MS 1000U

typedef struct pwm_fan{
	device*dev;
	pwm_device*pwm;
	pwm_state pwm_state;
	regulator*supply;
	thermal_cooling_device cooling;
	mutex lock;
	task*tach_worker;
	uint32_t*levels;
	uint64_t tach_pulses;
	unsigned level_count;
	unsigned cooling_state;
	unsigned pwm_value;
	unsigned tach_irq;
	unsigned pulses_per_revolution;
	unsigned rpm;
	unsigned start_percent;
	unsigned start_us;
	unsigned shutdown_pwm;
	bool supply_enabled;
	bool pwm_enabled;
	bool tach_irq_registered;
	bool tach_worker_stop;
	bool notifier_registered;
	bool shutting_down;
}pwm_fan;

static bool pwm_fan_property_present(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static uint64_t pwm_fan_scale(uint64_t period,unsigned value,unsigned scale){
	uint64_t quotient,remainder;
	if(!scale)return 0;
	quotient=period/scale;
	remainder=period%scale;
	return quotient*value+(remainder*value+scale-1U)/scale;
}

static int pwm_fan_supply_set(pwm_fan*fan,bool enable){
	int r=0;
	if(!fan->supply||fan->supply_enabled==enable)return 0;
	if(enable)r=regulator_enable(fan->supply);
	else r=regulator_disable(fan->supply);
	if(!r)fan->supply_enabled=enable;
	return r;
}

static int pwm_fan_apply_locked(pwm_fan*fan,unsigned value,bool shutdown){
	pwm_state state;
	uint64_t duty,boost;
	bool newly_powered=false,stopped;
	int r;
	if(unlikely(!fan||!fan->pwm||value>PWM_FAN_MAX_PWM))return EINVAL;
	if(fan->shutting_down&&!shutdown)return ECANCELED;
	state=fan->pwm_state;
	if(!value){
		state.duty_cycle_ns=0;
		state.enabled=false;
		r=pwm_apply_state(fan->pwm,&state);
		if(!r){
			fan->pwm_state=state;
			fan->pwm_enabled=false;
			fan->pwm_value=0;
		}
		return r;
	}
	stopped=!fan->pwm_enabled||!fan->pwm_value;
	if(!fan->supply_enabled){
		if((r=pwm_fan_supply_set(fan,true))!=0)return r;
		newly_powered=true;
	}
	duty=pwm_fan_scale(state.period_ns,value,PWM_FAN_MAX_PWM);
	if(stopped&&fan->start_percent){
		boost=pwm_fan_scale(state.period_ns,fan->start_percent,100U);
		if(boost>duty){
			state.duty_cycle_ns=boost;
			state.enabled=true;
			if((r=pwm_apply_state(fan->pwm,&state))!=0)goto fail_power;
			fan->pwm_enabled=true;
			// the spin-up, often a quarter second, slept rather than spun: fan->lock is a mutex
			if(fan->start_us>=1000)task_msleep((fan->start_us+999)/1000);
			else if(fan->start_us)usleep(fan->start_us);
		}
	}
	state.duty_cycle_ns=duty;
	state.enabled=true;
	if((r=pwm_apply_state(fan->pwm,&state))!=0)goto fail_power;
	fan->pwm_state=state;
	fan->pwm_enabled=true;
	fan->pwm_value=value;
	return 0;
fail_power:
	if(newly_powered){
		pwm_state off=state;
		off.duty_cycle_ns=0;
		off.enabled=false;
		(void)pwm_apply_state(fan->pwm,&off);
		fan->pwm_enabled=false;
		(void)pwm_fan_supply_set(fan,false);
	}
	return r;
}

static int pwm_fan_set_pwm(pwm_fan*fan,unsigned value){
	int r;
	if(unlikely(!fan))return EINVAL;
	if((r=mutex_lock(&fan->lock))!=0)return r;
	r=pwm_fan_apply_locked(fan,value,false);
	mutex_unlock(&fan->lock);
	return r;
}

static int pwm_fan_get_max_state(thermal_cooling_device*cooling,unsigned*state){
	pwm_fan*fan=cooling?cooling->private:NULL;
	if(unlikely(!fan||!state||!fan->level_count))return EINVAL;
	*state=fan->level_count-1U;
	return 0;
}

static int pwm_fan_get_cur_state(thermal_cooling_device*cooling,unsigned*state){
	pwm_fan*fan=cooling?cooling->private:NULL;
	int r;
	if(unlikely(!fan||!state))return EINVAL;
	if((r=mutex_lock(&fan->lock))!=0)return r;
	*state=fan->cooling_state;
	mutex_unlock(&fan->lock);
	return 0;
}

static int pwm_fan_set_cur_state(thermal_cooling_device*cooling,unsigned state){
	pwm_fan*fan=cooling?cooling->private:NULL;
	int r;
	if(unlikely(!fan||state>=fan->level_count))return EINVAL;
	if((r=mutex_lock(&fan->lock))!=0)return r;
	if(state==fan->cooling_state)r=0;
	else if((r=pwm_fan_apply_locked(fan,fan->levels[state],false))==0)
		fan->cooling_state=state;
	mutex_unlock(&fan->lock);
	return r;
}

static const thermal_cooling_device_ops pwm_fan_cooling_ops={
	.get_max_state=pwm_fan_get_max_state,
	.get_cur_state=pwm_fan_get_cur_state,
	.set_cur_state=pwm_fan_set_cur_state,
};

static bool pwm_fan_tach_irq(unsigned irq,void*arg){
	pwm_fan*fan=arg;
	(void)irq;
	if(!fan)return false;
	__atomic_add_fetch(&fan->tach_pulses,1U,__ATOMIC_RELAXED);
	return true;
}

static unsigned pwm_fan_calculate_rpm(uint64_t pulses,uint64_t denominator){
	const uint64_t scale=60000U;
	uint64_t quotient,remainder,base,divided,modulo,threshold;
	unsigned low=0,high=(unsigned)scale,mid;
	if(!denominator)return 0;
	quotient=pulses/denominator;
	if(quotient>UINT_MAX/scale)return UINT_MAX;
	base=quotient*scale;
	if(base>=UINT_MAX)return UINT_MAX;
	remainder=pulses%denominator;
	divided=denominator/scale,modulo=denominator%scale;
	/* Find floor(remainder * scale / denominator) without overflowing. */
	while(low+1U<high){
		mid=low+(high-low)/2U;
		threshold=(uint64_t)mid*divided+
			((uint64_t)mid*modulo+scale-1U)/scale;
		if(remainder>=threshold)low=mid;
		else high=mid;
	}
	if((uint64_t)low>UINT_MAX-base)return UINT_MAX;
	return (unsigned)(base+low);
}

static int pwm_fan_tach_worker(void*arg){
	pwm_fan*fan=arg;
	uint64_t pulses,elapsed,last,now,denominator;
	if(unlikely(!fan))return EINVAL;
	last=timer_read_milliseconds();
	while(!__atomic_load_n(&fan->tach_worker_stop,__ATOMIC_ACQUIRE)){
		task_msleep(PWM_FAN_TACH_PERIOD_MS);
		if(__atomic_load_n(&fan->tach_worker_stop,__ATOMIC_ACQUIRE))break;
		now=timer_read_milliseconds();
		elapsed=now-last;
		last=now;
		pulses=__atomic_exchange_n(
			&fan->tach_pulses,
			0,
			__ATOMIC_ACQ_REL
		);
		denominator=(uint64_t)fan->pulses_per_revolution*elapsed;
		fan->rpm=pwm_fan_calculate_rpm(pulses,denominator);
	}
	return 0;
}

static int pwm_fan_parse_levels(pwm_fan*fan){
	int count;
	uint32_t value;
	count=of_count_u32(&fan->dev->of,"cooling-levels");
	if(count<0){
		fan->levels=zalloc(2U*sizeof(*fan->levels));
		if(!fan->levels)return ENOMEM;
		fan->levels[0]=0;
		fan->levels[1]=PWM_FAN_MAX_PWM;
		fan->level_count=2;
		return 0;
	}
	if(!count||(size_t)count>SIZE_MAX/sizeof(*fan->levels))return EINVAL;
	fan->levels=zalloc((size_t)count*sizeof(*fan->levels));
	if(unlikely(!fan->levels))return ENOMEM;
	for(int i=0;i<count;i++){
		bool invalid=of_read_u32_index(&fan->dev->of,"cooling-levels",i,&value)!=0;
		if(!invalid)invalid=value>PWM_FAN_MAX_PWM||(i&&value<fan->levels[i-1]);
		if(invalid)return EINVAL;
		fan->levels[i]=value;
	}
	fan->level_count=(unsigned)count;
	return 0;
}

static int pwm_fan_parse_properties(pwm_fan*fan){
	uint32_t value;
	int r;
	if((r=pwm_fan_parse_levels(fan))!=0)return r;
	if(of_read_u32(&fan->dev->of,"pulses-per-revolution",&value)==0){
		if(!value||value>4U)return EINVAL;
		fan->pulses_per_revolution=value;
	}else fan->pulses_per_revolution=PWM_FAN_DEFAULT_PPR;
	if(of_read_u32(&fan->dev->of,"fan-stop-to-start-percent",&value)==0){
		if(value>100U)return EINVAL;
		fan->start_percent=value;
	}
	if(of_read_u32(&fan->dev->of,"fan-stop-to-start-us",&value)==0)
		fan->start_us=value;
	else fan->start_us=PWM_FAN_DEFAULT_START_US;
	if(of_read_u32(&fan->dev->of,"fan-shutdown-percent",&value)==0){
		if(value>100U)return EINVAL;
		fan->shutdown_pwm=(value*PWM_FAN_MAX_PWM)/100U;
	}
	return 0;
}

static void pwm_fan_force_off(pwm_fan*fan){
	pwm_state state;
	if(!fan||!fan->pwm)return;
	state=fan->pwm_state;
	state.duty_cycle_ns=0;
	state.enabled=false;
	(void)pwm_apply_state(fan->pwm,&state);
	if(fan->supply_enabled)(void)pwm_fan_supply_set(fan,false);
	fan->pwm_state=state;
	fan->pwm_enabled=false;
	fan->pwm_value=0;
}

static void pwm_fan_reboot(kern_reboot_notify_data*notify){
	pwm_fan*fan=notify?notify->data:NULL;
	if(!fan)return;
	__atomic_store_n(&fan->shutting_down,true,__ATOMIC_RELEASE);
	if(mutex_lock(&fan->lock)!=0)return;
	if(fan->shutdown_pwm)
		(void)pwm_fan_apply_locked(fan,fan->shutdown_pwm,true);
	else pwm_fan_force_off(fan);
	mutex_unlock(&fan->lock);
}

static void pwm_fan_stop_tach(pwm_fan*fan){
	int r;
	if(!fan)return;
	__atomic_store_n(&fan->tach_worker_stop,true,__ATOMIC_RELEASE);
	if(fan->tach_worker){
		(void)task_wake(fan->tach_worker);
		do{
			r=task_join(fan->tach_worker,NULL);
		}while(r==EINTR);
		if(r)dev_warn(fan->dev,"failed to join tachometer worker: %s",strerror(r));
		fan->tach_worker=NULL;
	}
	if(fan->tach_irq_registered){
		irq_disable(fan->tach_irq);
		(void)irq_unregister_handler(fan->tach_irq,pwm_fan_tach_irq,fan);
		fan->tach_irq_registered=false;
	}
}

static void pwm_fan_cleanup(pwm_fan*fan){
	if(!fan)return;
	if(fan->cooling.registered)
		(void)thermal_cooling_device_unregister(&fan->cooling);
	if(fan->notifier_registered)(void)kern_reboot_notify_unregister(REBOOT_PRIO_PRE,pwm_fan_reboot,fan);
	fan->notifier_registered=false;
	pwm_fan_stop_tach(fan);
	if(mutex_lock(&fan->lock)==0){
		pwm_fan_force_off(fan);
		mutex_unlock(&fan->lock);
	}
	if(fan->pwm){
		pwm_put(fan->pwm);
		fan->pwm=NULL;
	}
	if(fan->supply){
		regulator_put(fan->supply);
		fan->supply=NULL;
	}
	free(fan->levels);
	fan->levels=NULL;
	fan->level_count=0;
}

static int pwm_fan_probe(device*dev){
	pwm_fan*fan;
	irq_type irq_type;
	task*worker;
	unsigned initial;
	int r;
	if(unlikely(!dev||!(fan=dev->data)))return EINVAL;
	fan->dev=dev;
	mutex_init(&fan->lock,"pwm-fan");
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	if(!(fan->pwm=pwm_get(dev,NULL)))return errno?:EPROBE_DEFER;
	r=pwm_init_state(fan->pwm,&fan->pwm_state);
	if(r||!fan->pwm_state.period_ns)goto fail;
	errno=0;
	fan->supply=regulator_get_optional(dev,"fan");
	if(!fan->supply&&errno!=ENODEV){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	errno=0;
	if((r=pwm_fan_parse_properties(fan))!=0)goto fail;
	if(pwm_fan_property_present(dev,"interrupts")||pwm_fan_property_present(dev,"interrupts-extended")){
		if((r=of_irq_get(&dev->of,0,&fan->tach_irq,&irq_type))!=0)goto fail;
		if((r=irq_register(fan->tach_irq,pwm_fan_tach_irq,fan,"pwm-fan-tach"))!=0)goto fail;
		fan->tach_irq_registered=true;
		if(irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(fan->tach_irq,irq_type))!=0)goto fail;
		irq_enable(fan->tach_irq);
	}
	initial=fan->levels[fan->level_count-1U];
	if((r=pwm_fan_set_pwm(fan,initial))!=0)goto fail;
	fan->cooling_state=fan->level_count-1U;
	if((r=kern_reboot_notify_register(REBOOT_PRIO_PRE,pwm_fan_reboot,fan))!=0)goto fail;
	fan->notifier_registered=true;
	fan->cooling=(thermal_cooling_device){
		.name=dev->id,
		.dev=dev,
		.ops=&pwm_fan_cooling_ops,
		.private=fan,
	};
	if((r=thermal_cooling_device_register(&fan->cooling))!=0)goto fail;
	/* No fatal probe path follows task creation; boot probes precede sched_start. */
	if(fan->tach_irq_registered){
		worker=task_create_kernel_ex(
			"pwm-fan-tach",
			pwm_fan_tach_worker,
			fan,
			TASK_PRIORITY_DEFAULT,
			false
		);
		if(!worker)r=errno?:ENOMEM;
		else if((r=task_start(worker))!=0){
			task_free(worker);
			worker=NULL;
		}
		if(!worker){
			dev_warn(dev,"tachometer worker unavailable: %s",strerror(r));
			irq_disable(fan->tach_irq);
			(void)irq_unregister_handler(fan->tach_irq,pwm_fan_tach_irq,fan);
			fan->tach_irq_registered=false;
		}else fan->tach_worker=worker;
	}
	dev_info(
		dev,
		"PWM fan (%u cooling states, period %"FMT_U64" ns%s)",
		fan->level_count,
		fan->pwm_state.period_ns,
		fan->tach_irq_registered?", tachometer":""
	);
	return 0;
fail:
	pwm_fan_cleanup(fan);
	return r?:EINVAL;
}

void pwm_fan_test_reboot(device*dev){
	kern_reboot_notify_data notify={.data=dev&&dev->status==DEVICE_STARTED?dev->data:NULL};
	if(notify.data)pwm_fan_reboot(&notify);
}

int pwm_fan_test_hold_lock(device*dev,bool hold){
	pwm_fan*fan=dev&&dev->status==DEVICE_STARTED?dev->data:NULL;
	if(!fan)return ENODEV;
	if(!hold){mutex_unlock(&fan->lock);return 0;}
	return mutex_lock(&fan->lock);
}

thermal_cooling_device*pwm_fan_cooling(device*dev){
	pwm_fan*fan=dev&&dev->status==DEVICE_STARTED?dev->data:NULL;
	return fan&&fan->cooling.ops?&fan->cooling:NULL;
}

static int pwm_fan_remove(device*dev){
	if(unlikely(!dev||!dev->data))return EINVAL;
	pwm_fan_cleanup(dev->data);
	return 0;
}

#endif
static const of_match pwm_fan_matches[]={
	{"pwm-fan",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(pwm_fan_acpi,pwm_fan_matches,false);
#else
extern const struct driver_acpi_ops pwm_fan_acpi;

static driver pwm_fan_driver={
	.acpi=&pwm_fan_acpi,
	.id="pwm-fan",
	.name="PWM fan",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(pwm_fan),
	.probe=pwm_fan_probe,
	.remove=pwm_fan_remove,
	.of=(of_match*)pwm_fan_matches,
};
REGISTER_DRIVER(pwm_fan_driver);
#endif
