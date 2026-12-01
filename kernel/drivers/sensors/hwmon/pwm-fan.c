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
#include<kernel/sensors/hwmon.h>
#include<kernel/connections/gpio.h>
#include"pwm-fan.h"

#define PWM_FAN_MAX_PWM 255U
#define PWM_FAN_DEFAULT_PPR 2U
#define PWM_FAN_DEFAULT_START_US 250000U
#define PWM_FAN_TACH_PERIOD_MS 1000U
/* docs/design/vendor-pwm-fan.md decision 6: a stall is this many empty windows while running. */
#define PWM_FAN_STALL_WINDOWS 3U
/* More edges than this in one window is a storm, not a fan (120000 RPM at two per revolution). */
#define PWM_FAN_STORM_EDGES 4000U
#define PWM_FAN_REBOOT_LOCK_MS 500U
#define PWM_FAN_MAX_LEVEL_VENDOR 254U

typedef struct pwm_fan{
	device*dev;
	pwm_device*pwm;
	pwm_state pwm_state;
	regulator*supply;
	/* The vendor gpio5-pwm binding (docs/design/vendor-pwm-fan.md): power switch and tachometer. */
	gpio_desc*enable;
	gpio_desc*tach;
	hwmon_device hwmon;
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
	unsigned initial_state;
	unsigned empty_windows;
	unsigned vendor_level;
	bool vendor;
	/* The switch is known to be on: a cut that failed leaves it set. */
	bool switched_on;
	bool enable_claimed;
	bool tach_claimed;
	/* The PWM has a usable period: only then has the driver anything to stop. */
	bool pwm_ready;
	bool tach_stalled;
	bool tach_failed;
	bool supply_enabled;
	bool pwm_enabled;
	bool tach_irq_registered;
	bool tach_worker_stop;
	bool notifier_registered;
	bool hwmon_registered;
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

/*
 * Cut the fan's power: the switch first, then its supply. A switch that will
 * not cut is returned at once: the caller must not then take the PWM away
 * from a powered fan.
 */
static int pwm_fan_power_off(pwm_fan*fan){
	int r;
	if(fan->enable){
		if((r=gpiod_set_value(fan->enable,false))!=0){
			dev_warn(fan->dev,"failed to cut the fan switch: %s",strerror(r));
			return r;
		}
		fan->switched_on=false;
	}
	if(fan->supply_enabled&&(r=pwm_fan_supply_set(fan,false))!=0){
		dev_warn(fan->dev,"failed to cut the fan supply: %s",strerror(r));
		return r;
	}
	return 0;
}

static int pwm_fan_power_on(pwm_fan*fan,bool shutdown){
	int r;
	if((r=pwm_fan_supply_set(fan,true))!=0)return r;
	if(fan->enable){
		/* The reboot notifier may have cut the switch: never power the fan after it. */
		if(__atomic_load_n(&fan->shutting_down,__ATOMIC_ACQUIRE)&&!shutdown)return ECANCELED;
		if((r=gpiod_set_value(fan->enable,true))!=0)return r;
		fan->switched_on=true;
	}
	return 0;
}

/* Whether the fan may still turn: its switch, else its supply, else its PWM decides. */
static bool pwm_fan_powered(const pwm_fan*fan){
	if(fan->enable)return fan->switched_on;
	if(fan->supply)return fan->supply_enabled;
	return fan->pwm_enabled&&__atomic_load_n(&fan->pwm_value,__ATOMIC_RELAXED);
}

/*
 * Decision 5: no step passes the fan a full-speed input while it is powered.
 * Falling to 0 cuts the power, then disables the PWM; rising from 0 programs
 * the duty, then powers the fan; between levels above 0 only the duty moves.
 * On an error the caller powers the fan down (pwm_fan_force_off()).
 */
static int pwm_fan_apply_locked(pwm_fan*fan,unsigned value,bool shutdown){
	pwm_state state;
	uint64_t duty,boost,first;
	bool stopped;
	int r;
	if(unlikely(!fan||!fan->pwm||value>PWM_FAN_MAX_PWM))return EINVAL;
	if(fan->shutting_down&&!shutdown)return ECANCELED;
	state=fan->pwm_state;
	if(!value){
		if((r=pwm_fan_power_off(fan))!=0){
			/* A supply that held after the switch cut: unpowered all the same, so recorded stopped. */
			if(!pwm_fan_powered(fan))__atomic_store_n(&fan->pwm_value,0U,__ATOMIC_RELAXED);
			return r;
		}
		state.duty_cycle_ns=0;
		state.enabled=false;
		if((r=pwm_apply_state(fan->pwm,&state))!=0){
			/* Cut off by its switch or supply: stopped, so the next rise powers it again. */
			if(fan->enable||fan->supply)__atomic_store_n(&fan->pwm_value,0U,__ATOMIC_RELAXED);
			return r;
		}
		fan->pwm_state=state;
		fan->pwm_enabled=false;
		__atomic_store_n(&fan->pwm_value,0U,__ATOMIC_RELAXED);
		return 0;
	}
	stopped=!fan->pwm_enabled||!fan->pwm_value;
	duty=pwm_fan_scale(state.period_ns,value,PWM_FAN_MAX_PWM);
	boost=stopped&&fan->start_percent?pwm_fan_scale(state.period_ns,fan->start_percent,100U):0;
	first=boost>duty?boost:duty;
	state.duty_cycle_ns=first;
	state.enabled=true;
	if((r=pwm_apply_state(fan->pwm,&state))!=0)return r;
	fan->pwm_state=state;
	fan->pwm_enabled=true;
	if(stopped&&(r=pwm_fan_power_on(fan,shutdown))!=0)return r;
	if(first!=duty){
		// the spin-up, often a quarter second, slept rather than spun: fan->lock is a mutex
		if(fan->start_us>=1000)task_msleep((fan->start_us+999)/1000);
		else if(fan->start_us)usleep(fan->start_us);
		state.duty_cycle_ns=duty;
		if((r=pwm_apply_state(fan->pwm,&state))!=0)return r;
		fan->pwm_state=state;
	}
	__atomic_store_n(&fan->pwm_value,value,__ATOMIC_RELAXED);
	return 0;
}

static int pwm_fan_force_off(pwm_fan*fan);

/* After a failed change: a fan that may still turn keeps its level, any other is at 0. */
static void pwm_fan_change_failed(pwm_fan*fan,unsigned target){
	if(target)(void)pwm_fan_force_off(fan);
	if(!pwm_fan_powered(fan))fan->cooling_state=0;
}

static int pwm_fan_set_pwm(pwm_fan*fan,unsigned value){
	int r;
	if(unlikely(!fan))return EINVAL;
	if((r=mutex_lock(&fan->lock))!=0)return r;
	if((r=pwm_fan_apply_locked(fan,value,false))!=0)pwm_fan_change_failed(fan,value);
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
	/* A failed change ends unpowered, the PWM off, at level 0, unless the switch would not cut. */
	else pwm_fan_change_failed(fan,fan->levels[state]);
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
		if(pulses>PWM_FAN_STORM_EDGES){
			if(fan->tach_irq_registered)irq_disable(fan->tach_irq);
			if(!__atomic_exchange_n(&fan->tach_failed,true,__ATOMIC_ACQ_REL))
				dev_warn(fan->dev,"tachometer storm, %"FMT_U64" edges in %"FMT_U64" ms: tachometer disabled",pulses,elapsed);
			break;
		}
		denominator=(uint64_t)fan->pulses_per_revolution*elapsed;
		__atomic_store_n(&fan->rpm,pwm_fan_calculate_rpm(pulses,denominator),__ATOMIC_RELAXED);
		if(!__atomic_load_n(&fan->pwm_value,__ATOMIC_RELAXED)||pulses){
			fan->empty_windows=0;
			__atomic_store_n(&fan->tach_stalled,false,__ATOMIC_RELEASE);
		}else if(++fan->empty_windows>=PWM_FAN_STALL_WINDOWS&&
			!__atomic_exchange_n(&fan->tach_stalled,true,__ATOMIC_ACQ_REL))
			dev_warn(fan->dev,"fan stalled: no tachometer edge in %u windows while running",fan->empty_windows);
	}
	return 0;
}

/* A vendor value: ENOENT when absent, EINVAL unless exactly one cell. */
static int pwm_fan_vendor_u32(pwm_fan*fan,const char*name,uint32_t*value){
	fdt tree=of_node_get_fdt(&fan->dev->of);
	int len=-1;
	const fdt32_t*v=tree?fdt_getprop(tree,fan->dev->of.node,name,&len):NULL;
	if(!v)return ENOENT;
	if(len!=4){
		dev_err(fan->dev,"%s is not one cell",name);
		return EINVAL;
	}
	*value=fdt32_to_cpu(*v);
	return 0;
}

/* Decision 4: the vendor values, each checked; a violation fails the probe. */
static int pwm_fan_vendor_values(pwm_fan*fan){
	uint32_t duty=0,period_ns=0,on=0;
	uint64_t period=fan->pwm_state.period_ns,value;
	if(!fan->pwm->args_valid||!period){
		dev_err(fan->dev,"pwms gives no period");
		return EINVAL;
	}
	int r;
	if((r=pwm_fan_vendor_u32(fan,"gpio5-pwm-period-ns",&period_ns))!=ENOENT&&(r||period_ns!=period)){
		dev_err(fan->dev,"gpio5-pwm-period-ns differs from the pwms period %"FMT_U64,period);
		return EINVAL;
	}
	if(pwm_fan_vendor_u32(fan,"gpio5-pwm-duty-ns",&duty)||!duty||duty>=period){
		dev_err(fan->dev,"gpio5-pwm-duty-ns missing or outside 1 to %"FMT_U64,period-1U);
		return EINVAL;
	}
	if((r=pwm_fan_vendor_u32(fan,"gpio5-pwm-state",&on))!=ENOENT&&(r||on>1U)){
		dev_err(fan->dev,"gpio5-pwm-state must be 0 or 1");
		return EINVAL;
	}
	/* 64-bit: duty and period are 32-bit values. */
	value=((uint64_t)duty*PWM_FAN_MAX_PWM+period/2U)/period;
	if(!value)value=1;
	if(value>PWM_FAN_MAX_LEVEL_VENDOR)value=PWM_FAN_MAX_LEVEL_VENDOR;
	fan->vendor_level=(unsigned)value;
	if(pwm_fan_property_present(fan->dev,"cooling-levels"))return 0;
	fan->levels=zalloc(3U*sizeof(*fan->levels));
	if(!fan->levels)return ENOMEM;
	fan->levels[0]=0;
	fan->levels[1]=(uint32_t)value;
	fan->levels[2]=PWM_FAN_MAX_PWM;
	fan->level_count=3;
	return 0;
}

static int pwm_fan_parse_levels(pwm_fan*fan){
	int count;
	uint32_t value;
	if(fan->levels)return 0;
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
		/* The vendor binding's levels are strictly increasing from 0 (decision 4). */
		if(!invalid&&fan->vendor)invalid=(!i&&value)||(i&&value==fan->levels[i-1]);
		if(invalid)return EINVAL;
		fan->levels[i]=value;
	}
	fan->level_count=(unsigned)count;
	/* The vendor binding needs a level to run at: off and at least one more. */
	if(fan->vendor&&count<2){
		dev_err(fan->dev,"cooling-levels needs a level above 0");
		return EINVAL;
	}
	return 0;
}

/* An optional property: ENOENT when absent, EINVAL unless exactly one cell. */
static int pwm_fan_optional_u32(pwm_fan*fan,const char*name,uint32_t*value){
	fdt tree=of_node_get_fdt(&fan->dev->of);
	int len=-1;
	const fdt32_t*v=tree?fdt_getprop(tree,fan->dev->of.node,name,&len):NULL;
	if(!v)return ENOENT;
	if(len!=4){
		dev_err(fan->dev,"%s is not one cell",name);
		return EINVAL;
	}
	*value=fdt32_to_cpu(*v);
	return 0;
}

/* Each optional property, when present, must be one valid cell: a malformed one fails the probe. */
static int pwm_fan_parse_properties(pwm_fan*fan){
	uint32_t value;
	int r;
	if((r=pwm_fan_parse_levels(fan))!=0)return r;
	fan->pulses_per_revolution=PWM_FAN_DEFAULT_PPR;
	if((r=pwm_fan_optional_u32(fan,"pulses-per-revolution",&value))!=ENOENT){
		if(r||!value||value>4U)return EINVAL;
		fan->pulses_per_revolution=value;
	}
	if((r=pwm_fan_optional_u32(fan,"fan-stop-to-start-percent",&value))!=ENOENT){
		if(r||value>100U)return EINVAL;
		fan->start_percent=value;
	}
	fan->start_us=PWM_FAN_DEFAULT_START_US;
	if((r=pwm_fan_optional_u32(fan,"fan-stop-to-start-us",&value))!=ENOENT){
		if(r)return EINVAL;
		fan->start_us=value;
	}
	if((r=pwm_fan_optional_u32(fan,"fan-shutdown-percent",&value))!=ENOENT){
		if(r||value>100U)return EINVAL;
		fan->shutdown_pwm=(value*PWM_FAN_MAX_PWM)/100U;
	}
	return 0;
}

static int pwm_fan_force_off(pwm_fan*fan){
	pwm_state state;
	int r;
	if(!fan||!fan->pwm)return 0;
	if((r=pwm_fan_power_off(fan))!=0)return r;
	if(!fan->pwm_ready)return 0;
	state=fan->pwm_state;
	state.duty_cycle_ns=0;
	state.enabled=false;
	if((r=pwm_apply_state(fan->pwm,&state))!=0){
		dev_warn(fan->dev,"failed to disable the fan PWM: %s",strerror(r));
		/* A fan with neither switch nor supply is still driven: that is a failure. */
		if(!fan->enable&&!fan->supply)return r;
	}else{
		fan->pwm_state=state;
		fan->pwm_enabled=false;
	}
	__atomic_store_n(&fan->pwm_value,0U,__ATOMIC_RELAXED);
	return 0;
}

static void pwm_fan_reboot(kern_reboot_notify_data*notify){
	pwm_fan*fan=notify?notify->data:NULL;
	if(!fan)return;
	__atomic_store_n(&fan->shutting_down,true,__ATOMIC_RELEASE);
	/* A switched fan is always cut, first, without the lock: one GPIO write. */
	if(fan->enable)(void)gpiod_set_value(fan->enable,false);
	if(mutex_lock_uninterruptible_timeout(&fan->lock,PWM_FAN_REBOOT_LOCK_MS)!=0){
		/* A change in flight may have raised it again before it saw shutting_down. */
		if(fan->enable)(void)gpiod_set_value(fan->enable,false);
		return;
	}
	/*
	 * fan-shutdown-percent keeps a fan without a switch turning, as Linux
	 * does; a switched fan, or one whose shutdown level fails, ends off.
	 */
	if(!fan->shutdown_pwm||fan->enable||pwm_fan_apply_locked(fan,fan->shutdown_pwm,true)!=0)
		(void)pwm_fan_force_off(fan);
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

/* Fails, freeing nothing, while a reading or the cooling device is still in use. */
static int pwm_fan_cleanup(pwm_fan*fan){
	int r;
	if(!fan)return 0;
	if(fan->hwmon_registered){
		if((r=hwmon_device_unregister(&fan->hwmon))!=0)return r;
		fan->hwmon_registered=false;
	}
	if(fan->cooling.registered&&(r=thermal_cooling_device_unregister(&fan->cooling))!=0)return r;
	if(fan->notifier_registered)(void)kern_reboot_notify_unregister(REBOOT_PRIO_PRE,pwm_fan_reboot,fan);
	fan->notifier_registered=false;
	pwm_fan_stop_tach(fan);
	mutex_lock_uninterruptible(&fan->lock);
	r=pwm_fan_force_off(fan);
	mutex_unlock(&fan->lock);
	/* Still powered or driven: free nothing, so a later remove can try again. */
	if(r)return r;
	if(fan->pwm){
		pwm_put(fan->pwm);
		fan->pwm=NULL;
	}
	fan->pwm_ready=false;
	if(fan->enable){
		if(fan->enable_claimed)gpiod_free(fan->enable);
		fan->enable_claimed=false;
		gpiod_put(fan->enable);
		fan->enable=NULL;
	}
	if(fan->tach){
		if(fan->tach_claimed)gpiod_free(fan->tach);
		fan->tach_claimed=false;
		gpiod_put(fan->tach);
		fan->tach=NULL;
	}
	if(fan->supply){
		regulator_put(fan->supply);
		fan->supply=NULL;
	}
	free(fan->levels);
	fan->levels=NULL;
	fan->level_count=0;
	return 0;
}

static const hwmon_channel_info pwm_fan_channels[]={
	{.type=HWMON_SENSOR_FAN,.number=1,.label="fan"},
	{.type=HWMON_SENSOR_PWM,.number=1,.label="pwm"},
};
/* Without a tachometer: only pwm1_input. */
static const hwmon_channel_info*const pwm_fan_pwm_channel=&pwm_fan_channels[1];

/* RPM (0 while stopped or without a tachometer) and the applied 0 to 255 value. */
static int pwm_fan_hwmon_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	pwm_fan*fan=hwmon?hwmon->private:NULL;
	if(unlikely(!fan||!value))return EINVAL;
	unsigned pwm=__atomic_load_n(&fan->pwm_value,__ATOMIC_RELAXED);
	if(channel>=hwmon->channel_count)return EINVAL;
	switch(hwmon->channel_info[channel].type){
		case HWMON_SENSOR_FAN:
			/* A stopped fan is 0 RPM whatever its tachometer did. */
			if(!pwm){*value=0;return 0;}
			if(__atomic_load_n(&fan->tach_failed,__ATOMIC_ACQUIRE)||
			   __atomic_load_n(&fan->tach_stalled,__ATOMIC_ACQUIRE))return EIO;
			*value=__atomic_load_n(&fan->rpm,__ATOMIC_RELAXED);
			return 0;
		case HWMON_SENSOR_PWM:*value=pwm;return 0;
		default:return EINVAL;
	}
}
static const hwmon_ops pwm_fan_hwmon_ops={.read=pwm_fan_hwmon_read};

/* Decision 2: the switch is required and driven logically; decision 6: the tachometer is optional. */
static int pwm_fan_vendor_gpios(pwm_fan*fan){
	int r;
	if(!pwm_fan_property_present(fan->dev,"qcom,fan-en-gpio")&&!pwm_fan_property_present(fan->dev,"qcom,fan-en-gpios")){
		dev_err(fan->dev,"gpio5-pwm without qcom,fan-en-gpio is not driven: off could not mean unpowered");
		return EINVAL;
	}
	errno=0;
	if(!(fan->enable=gpiod_get(fan->dev,"qcom,fan-en",0)))return errno?:EINVAL;
	/* A descriptor is not a claim: a line another consumer holds is not ours to drive. */
	if((r=gpiod_request(fan->enable,fan->dev->id))!=0){
		/* Another consumer's line: drop the descriptor so nothing drives it. */
		gpiod_put(fan->enable);
		fan->enable=NULL;
		return r;
	}
	fan->enable_claimed=true;
	if((r=gpiod_direction_output(fan->enable,false))!=0)return r;
	if(!pwm_fan_property_present(fan->dev,"qcom,fan-fg-gpio")&&!pwm_fan_property_present(fan->dev,"qcom,fan-fg-gpios"))
		return 0;
	errno=0;
	if(!(fan->tach=gpiod_get(fan->dev,"qcom,fan-fg",0)))return errno?:EINVAL;
	if((r=gpiod_request(fan->tach,fan->dev->id))!=0){
		gpiod_put(fan->tach);
		fan->tach=NULL;
		return r;
	}
	fan->tach_claimed=true;
	/* The vendor flags cell is not a GPIO flag set: bias is the pinctrl state's. */
	if((r=gpiod_set_config(fan->tach,0))!=0||(r=gpiod_direction_input(fan->tach))!=0)return r;
	return 0;
}

static int pwm_fan_probe(device*dev){
	pwm_fan*fan;
	irq_type irq_type;
	task*worker;
	unsigned initial;
	int r;
	if(unlikely(!dev||!(fan=dev->data)))return EINVAL;
	fan->dev=dev;
	fan->vendor=of_is_compatible(&dev->of,"gpio5-pwm");
	/* A device probed again keeps its data: start every runtime field afresh. */
	fan->tach_worker_stop=false,fan->tach_failed=false,fan->tach_stalled=false;
	fan->shutting_down=false,fan->switched_on=false,fan->pwm_enabled=false,fan->supply_enabled=false;
	fan->pwm_ready=false;
	fan->empty_windows=0,fan->rpm=0,fan->tach_pulses=0,fan->pwm_value=0,fan->cooling_state=0;
	mutex_init(&fan->lock,"pwm-fan");
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	if(!(fan->pwm=pwm_get(dev,NULL)))return errno?:EPROBE_DEFER;
	r=pwm_init_state(fan->pwm,&fan->pwm_state);
	if(r||!fan->pwm_state.period_ns){
		if(fan->vendor)dev_err(dev,"pwms gives no period");
		r=r?:EINVAL;
		goto fail;
	}
	fan->pwm_ready=true;
	if(fan->vendor&&(r=pwm_fan_vendor_values(fan))!=0)goto fail;
	errno=0;
	fan->supply=regulator_get_optional(dev,"fan");
	if(!fan->supply&&errno!=ENODEV){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	errno=0;
	if((r=pwm_fan_parse_properties(fan))!=0)goto fail;
	if(fan->vendor&&(r=pwm_fan_vendor_gpios(fan))!=0)goto fail;
	if(fan->tach){
		/* The frequency generator line: count its falling edges, as for interrupts below. */
		if((r=gpiod_to_irq(fan->tach,&fan->tach_irq))!=0)goto fail;
		if((r=irq_register(fan->tach_irq,pwm_fan_tach_irq,fan,"pwm-fan-tach"))!=0)goto fail;
		fan->tach_irq_registered=true;
		if((r=irq_set_type(fan->tach_irq,IRQ_TYPE_EDGE_FALLING))!=0)goto fail;
		irq_enable(fan->tach_irq);
	}else if(!fan->vendor&&(pwm_fan_property_present(dev,"interrupts")||pwm_fan_property_present(dev,"interrupts-extended"))){
		if((r=of_irq_get(&dev->of,0,&fan->tach_irq,&irq_type))!=0)goto fail;
		if((r=irq_register(fan->tach_irq,pwm_fan_tach_irq,fan,"pwm-fan-tach"))!=0)goto fail;
		fan->tach_irq_registered=true;
		if(irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(fan->tach_irq,irq_type))!=0)goto fail;
		irq_enable(fan->tach_irq);
	}
	/* Linux starts at the top level for a thermal zone to lower; the vendor binding says itself. */
	fan->initial_state=fan->level_count-1U;
	/* Decision 3: the vendor level until a vote owns the fan, whatever gpio5-pwm-state says;
	   with cooling-levels, the lowest level at or above it. */
	if(fan->vendor){
		unsigned i;
		for(i=1;i<fan->level_count&&fan->levels[i]!=fan->vendor_level;i++);
		if(i==fan->level_count){
			dev_err(dev,"cooling-levels lacks the vendor level %u",fan->vendor_level);
			r=EINVAL;
			goto fail;
		}
		fan->initial_state=i;
	}
	initial=fan->levels[fan->initial_state];
	if((r=pwm_fan_set_pwm(fan,initial))!=0)goto fail;
	fan->cooling_state=fan->initial_state;
	if((r=kern_reboot_notify_register(REBOOT_PRIO_PRE,pwm_fan_reboot,fan))!=0)goto fail;
	fan->notifier_registered=true;
	fan->cooling=(thermal_cooling_device){
		.name=dev->id,
		.dev=dev,
		.ops=&pwm_fan_cooling_ops,
		.private=fan,
	};
	if((r=thermal_cooling_device_register(&fan->cooling))!=0)goto fail;
	/* Boot probes precede sched_start; a failure after this joins the worker in cleanup. */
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
	/* After the worker, so a fan whose worker could not start publishes no fan1_input. */
	fan->hwmon=(hwmon_device){
		.name=dev->id,
		.dev=dev,
		.ops=&pwm_fan_hwmon_ops,
		.channel_info=fan->tach_irq_registered?pwm_fan_channels:pwm_fan_pwm_channel,
		.channel_count=fan->tach_irq_registered?ARRAY_SIZE(pwm_fan_channels):1U,
		.private=fan,
	};
	if((r=hwmon_device_register(&fan->hwmon))!=0)goto fail;
	fan->hwmon_registered=true;
	dev_info(
		dev,
		"PWM fan (%u cooling states, period %"FMT_U64" ns%s)",
		fan->level_count,
		fan->pwm_state.period_ns,
		fan->tach_irq_registered?", tachometer":""
	);
	return 0;
fail:
	/* A fan that could not be powered down keeps its resources: the next remove continues. */
	if(pwm_fan_cleanup(fan)!=0){
		dev->remove_pending=true;
		dev_err(dev,"fan unwind-pending: the next remove continues it");
	}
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
	return pwm_fan_cleanup(dev->data);
}

#endif
static const of_match pwm_fan_matches[]={
	{"pwm-fan",NULL},
	{"gpio5-pwm",NULL},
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
