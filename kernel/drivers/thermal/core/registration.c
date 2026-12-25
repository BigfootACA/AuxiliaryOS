/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Thermal provider registration, governor worker and sensor handles. */

#define TAG "thermal"
#include "thermal-core.h"
#include <kernel/task/handoff.h>

static mutex thermal_governor_lock=mutex_initiator("thermal-governor");
static completion thermal_changed=completion_initiator("thermal-changed");
static bool thermal_bindings_dirty;

#ifdef CONFIG_SELFTEST
unsigned thermal_update_requests;
#endif

void thermal_device_update(thermal_device*thermal){
	if(!thermal||!__atomic_load_n(&thermal->registered,__ATOMIC_ACQUIRE))return;
#ifdef CONFIG_SELFTEST
	__atomic_add_fetch(&thermal_update_requests,1,__ATOMIC_RELEASE);
#endif
	complete(&thermal_changed);
}

static int thermal_native_read(struct sensor_device*sensor,unsigned channel,int64_t*value){
	thermal_device*thermal=sensor?sensor->private:NULL;
	int temperature,r;
	if(!thermal||!value||channel>=thermal->channels)return EINVAL;
	if((r=thermal_lock(&thermal->lock))!=0)return r;
	if(!thermal->registered||thermal->unregistering)r=ENODEV;
	else r=thermal->ops->get_temp(thermal,thermal->channel_base+channel,&temperature);
	mutex_unlock(&thermal->lock);
	if(!r)*value=thermal->native_channels[channel].type==SENSOR_TYPE_ADC_RAW?
		temperature:(int64_t)temperature*1000;
	return r;
}

static int thermal_native_xlate(struct sensor_device*sensor,const of_phandle_args*args,unsigned*channel){
	thermal_device*thermal=sensor?sensor->private:NULL;
	uint32_t value;
	if(!thermal||!args||!channel||args->args_count>1)return EINVAL;
	value=args->args_count?args->args[0]:thermal->channel_base;
	if(value<thermal->channel_base||value-thermal->channel_base>=thermal->channels)return ERANGE;
	if(thermal->ops->owns_channel&&!thermal->ops->owns_channel(thermal,value))return ENOENT;
	*channel=value-thermal->channel_base;
	return 0;
}

static int thermal_native_thresholds(struct sensor_device*sensor,unsigned channel,
	int64_t low,int64_t high,int64_t hysteresis){
	thermal_device*thermal=sensor?sensor->private:NULL;
	int low_mc,high_mc,r;
	(void)hysteresis;
	if(!thermal||channel>=thermal->channels)return EINVAL;
	low_mc=low<=INT_MIN*1000LL?INT_MIN:low>=INT_MAX*1000LL?INT_MAX:(int)(low/1000);
	high_mc=high<=INT_MIN*1000LL?INT_MIN:high>=INT_MAX*1000LL?INT_MAX:(int)(high/1000);
	if((r=thermal_lock(&thermal->lock))!=0)return r;
	if(!thermal->registered||thermal->unregistering)r=ENODEV;
	else if(thermal->ops->set_trips)
		r=thermal->ops->set_trips(thermal,thermal->channel_base+channel,low_mc,high_mc);
	else if(thermal->ops->set_high_trip){
		if(low!=INT64_MIN||high==INT64_MAX)r=EOPNOTSUPP;
		else r=thermal->ops->set_high_trip(thermal,
			thermal->channel_base+channel,high_mc);
	}
	else r=ENOTSUP;
	mutex_unlock(&thermal->lock);
	return r;
}

static const struct sensor_ops thermal_native_ops={
	.read=thermal_native_read,
	.set_thresholds=thermal_native_thresholds,
	.of_xlate=thermal_native_xlate,
};

static int thermal_native_register(thermal_device*thermal){
	unsigned flags=SENSOR_CH_PROCESSED;
	int r;
	if(!thermal->channels)return EINVAL;
	if(!thermal->native_channels)
		thermal->native_channels=zalloc(thermal->channels*sizeof(*thermal->native_channels));
	if(!thermal->native_channels)return ENOMEM;
	if(thermal->ops->set_trips||thermal->ops->set_high_trip)flags|=SENSOR_CH_THRESHOLD;
	for(unsigned i=0;i<thermal->channels;i++){
		enum sensor_type type=thermal->native_types?
			thermal->native_types[i]:SENSOR_TYPE_TEMPERATURE;
		thermal->native_channels[i]=(struct sensor_channel_spec){
			.type=type,.index=(uint16_t)(thermal->channel_base+i),
			.flags=type==SENSOR_TYPE_ADC_RAW?SENSOR_CH_RAW|SENSOR_CH_PROCESSED:flags,
			.scale={type==SENSOR_TYPE_ADC_RAW?1000:1,1},.label=thermal->name,
		};
	}
	thermal->native_sensor=(struct sensor_device){
		.name=thermal->name,.dev=thermal->dev,.ops=&thermal_native_ops,
		.channels=thermal->native_channels,.nchannels=thermal->channels,
		.class=thermal->native_class,.private=thermal,
		.thermal_bridge=true,
	};
	if((r=sensor_device_register(&thermal->native_sensor))!=0){
		free(thermal->native_channels);
		thermal->native_channels=NULL;
		return r;
	}
	thermal->native_registered=true;
	return 0;
}

static void thermal_native_unregister(thermal_device*thermal){
	if(!thermal)return;
	if(thermal->native_registered)sensor_device_unregister(&thermal->native_sensor);
	thermal->native_registered=false;
	free(thermal->native_channels);
	thermal->native_channels=NULL;
}

void thermal_cooling_begin(thermal_cooling_device*cooling){
	int r;
	cooling->governor_mapped=false;
	cooling->governor_valid=false;
	cooling->governor_failed=false;
	cooling->governor_unread=false;
	cooling->governor_target=0;
	r=thermal_cooling_get_cur_state(cooling,&cooling->governor_current);
	if(r)cooling->governor_failed=true;
}

unsigned thermal_cooling_step(thermal_cooling_device*cooling,unsigned delay){
	unsigned target=cooling->governor_target;
	int r;
	if(cooling->policy_valid)target=MAX(target,cooling->policy_vote);
	if(!cooling->policy_valid&&(!cooling->governor_mapped||
	   !cooling->governor_valid))return delay;
	if(cooling->governor_failed)return delay;
	if(cooling->governor_unread)target=MAX(target,cooling->governor_current);
	if(target<cooling->governor_current)target=MAX(target,cooling->governor_current-1U);
	if(target==cooling->governor_current)return delay;
	r=thermal_cooling_set_cur_state(cooling,target);
	if(r){
		log_warn("failed to set cooling device %s to state %u: %s",cooling->name,target,strerror(r));
		return delay;
	}
	thermal_cooling_bus_changed(cooling);
	/* One step at a time: an interrupt driven zone has no timer to take the next one. */
	return MIN(delay,THERMAL_POLL_DEFAULT_MS);
}

static void thermal_governor_poll(void){
	thermal_cooling_device*cooling;
	thermal_cooling_device*devices;
	thermal_zone*zones;
	unsigned delay=UINT_MAX,zone_delay;
	mutex_lock_uninterruptible(&thermal_governor_lock);
	mutex_lock_uninterruptible(&thermal_registry_lock);
	completion_reinit(&thermal_changed);
	if(thermal_bindings_dirty){
		thermal_rebind_locked();
		thermal_bindings_dirty=false;
	}
	devices=thermal_cooling_devices;
	zones=thermal_zones;
	/* Registration only prepends; removal also takes the governor lock. */
	mutex_unlock(&thermal_registry_lock);
	for(cooling=devices;cooling;cooling=cooling->next)
		thermal_cooling_begin(cooling);
	for(thermal_zone*zone=zones;zone;zone=zone->next){
		zone_delay=thermal_update_zone(zone);
		if(zone_delay)delay=MIN(delay,zone_delay);
	}
	for(cooling=devices;cooling;cooling=cooling->next)
		delay=thermal_cooling_step(cooling,delay);
	mutex_unlock(&thermal_governor_lock);
	if(delay==UINT_MAX)(void)wait_for_completion_handoff(&thermal_changed);
	else (void)wait_for_completion_handoff_timeout(&thermal_changed,delay);
}

static int thermal_governor_worker(void*arg){
	(void)arg;
	while(true)thermal_governor_poll();
	return 0;
}

static int thermal_worker_start_locked(void){
	task*worker;
	int r;
	if(thermal_worker||!thermal_zones)return 0;
	worker=task_create_kernel_ex("thermal-governor",thermal_governor_worker,NULL,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return errno?:ENOMEM;
	thermal_worker=worker;
	if((r=task_start(worker))!=0){
		thermal_worker=NULL;
		task_free(worker);
		return r;
	}
	return 0;
}

static void thermal_registry_changed_locked(void){
	int r;
	thermal_rebind_test_generation_bump();
	thermal_bindings_dirty=true;
	complete(&thermal_changed);
	if((r=thermal_worker_start_locked())!=0)log_warn("failed to start governor: %s",strerror(r));
}

void thermal_native_sensor_changed(device*dev,bool registered){
	int r=0;
	if(!dev||!dev->of.fdt)return;
	mutex_lock_uninterruptible(&thermal_governor_lock);
	mutex_lock_uninterruptible(&thermal_registry_lock);
	if(registered)r=thermal_parse_tree_locked(dev);
	if(!r)thermal_registry_changed_locked();
	mutex_unlock(&thermal_registry_lock);
	mutex_unlock(&thermal_governor_lock);
	if(r)log_warn("failed to parse native sensor thermal zones: %s",strerror(r));
}

void thermal_tree_release(fdt tree){
	mutex_lock_uninterruptible(&thermal_governor_lock);
	mutex_lock_uninterruptible(&thermal_registry_lock);
	thermal_tree_release_locked(tree);
	mutex_unlock(&thermal_registry_lock);
	mutex_unlock(&thermal_governor_lock);
}

int thermal_device_register(thermal_device*thermal){
	int r;
	if(
		unlikely(
			!thermal||!thermal->name||!thermal->name[0]||!thermal->dev||!thermal->ops||!thermal->ops->get_temp||
			!thermal->channels||thermal->channel_base>UINT_MAX-thermal->channels
		)
	)RET(EINVAL);
	if((r=thermal_lock(&thermal_registry_lock))!=0)return SETERR(r);
	if(__atomic_load_n(&thermal->registered,__ATOMIC_ACQUIRE)){
		mutex_unlock(&thermal_registry_lock);
		RET(EEXIST);
	}
	if((r=thermal_parse_tree_locked(thermal->dev))!=0){
		log_warn("thermal %s cannot parse its tree: %s",thermal->name,strerror(r));
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	mutex_init(&thermal->lock,thermal->name);
	thermal->registered=true;
	thermal->unregistering=false;
	if((r=thermal_native_register(thermal))!=0){
		log_warn("thermal %s cannot register its native sensor: %s",
			thermal->name,strerror(r));
		thermal->registered=false;
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	thermal_registry_changed_locked();
	mutex_unlock(&thermal_registry_lock);
	return 0;
}

int thermal_device_unregister(thermal_device*thermal){
	if(unlikely(!thermal))RET(EINVAL);
	mutex_lock_uninterruptible(&thermal_governor_lock);
	mutex_lock_uninterruptible(&thermal_registry_lock);
	if(!__atomic_load_n(&thermal->registered,__ATOMIC_ACQUIRE)){
		mutex_unlock(&thermal_registry_lock);
		mutex_unlock(&thermal_governor_lock);
		RET(ENOENT);
	}
	mutex_lock_uninterruptible(&thermal->lock);
	thermal->unregistering=true;
	thermal->registered=false;
	mutex_unlock(&thermal->lock);
	thermal_native_unregister(thermal);
	thermal_rebind_locked();
	thermal_registry_changed_locked();
	mutex_lock_uninterruptible(&thermal->lock);
	thermal->unregistering=false;
	mutex_unlock(&thermal->lock);
	mutex_unlock(&thermal_registry_lock);
	mutex_unlock(&thermal_governor_lock);
	return 0;
}

int thermal_cooling_device_register(thermal_cooling_device*cooling){
	thermal_cooling_device*it;
	unsigned maximum,current;
	int r;
	if(
		unlikely(
			!cooling||!cooling->name||!cooling->name[0]||!cooling->dev||!cooling->ops||!cooling->ops->get_max_state||
			!cooling->ops->get_cur_state||!cooling->ops->set_cur_state
		)
	)RET(EINVAL);
	if((r=thermal_lock(&thermal_registry_lock))!=0)return SETERR(r);
	for(it=thermal_cooling_devices;it;it=it->next)
		if(it==cooling||it->dev==cooling->dev||!strcmp(it->name,cooling->name))break;
	if(it){
		mutex_unlock(&thermal_registry_lock);
		RET(EEXIST);
	}
	if((r=thermal_parse_tree_locked(cooling->dev))!=0){
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	mutex_init(&cooling->lock,cooling->name);
	cooling->users=0;
	cooling->unregistering=false;
	cooling->policy_vote=0;
	cooling->policy_valid=false;
	cooling->registered=true;
	if(
		(r=thermal_cooling_get_max_state(cooling,&maximum))!=0||
		(r=thermal_cooling_get_cur_state(cooling,&current))!=0||current>maximum
	){
		cooling->registered=false;
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r?:ERANGE);
	}
	if((r=thermal_cooling_sysfs_add(cooling))!=0){
		cooling->registered=false;
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	cooling->next=thermal_cooling_devices;
	thermal_cooling_devices=cooling;
	thermal_registry_changed_locked();
	mutex_unlock(&thermal_registry_lock);
	return 0;
}

int thermal_cooling_vote(thermal_cooling_device*cooling,unsigned state){
	unsigned maximum;
	int r;
	if(unlikely(!cooling))return EINVAL;
	if((r=thermal_cooling_get_max_state(cooling,&maximum)))return r;
	if(state>maximum)return ERANGE;
	if((r=thermal_lock(&cooling->lock)))return r;
	if(!cooling->registered||cooling->unregistering)r=ENODEV;
	else{
		cooling->policy_vote=state;
		cooling->policy_valid=true;
		r=0;
	}
	mutex_unlock(&cooling->lock);
	if(!r)complete(&thermal_changed);
	return r;
}

int thermal_cooling_device_unregister(thermal_cooling_device*cooling){
	thermal_cooling_device**at;
	int r=0;
	if(unlikely(!cooling))RET(EINVAL);
	mutex_lock_uninterruptible(&thermal_governor_lock);
	mutex_lock_uninterruptible(&thermal_registry_lock);
	for(at=&thermal_cooling_devices;*at&&*at!=cooling;at=&(*at)->next);
	if(!*at){
		mutex_unlock(&thermal_registry_lock);
		mutex_unlock(&thermal_governor_lock);
		RET(ENOENT);
	}
	mutex_lock_uninterruptible(&cooling->lock);
	cooling->unregistering=true;
	mutex_unlock(&cooling->lock);
	thermal_rebind_locked();
	if(__atomic_load_n(&cooling->users,__ATOMIC_ACQUIRE)){
		mutex_lock_uninterruptible(&cooling->lock);
		cooling->unregistering=false;
		mutex_unlock(&cooling->lock);
		thermal_rebind_locked();
		mutex_unlock(&thermal_registry_lock);
		mutex_unlock(&thermal_governor_lock);
		return SETERR(EBUSY);
	}
	*at=cooling->next;
	cooling->next=NULL;
	mutex_lock_uninterruptible(&cooling->lock);
	cooling->registered=false;
	mutex_unlock(&cooling->lock);
	mutex_unlock(&thermal_registry_lock);
	mutex_unlock(&thermal_governor_lock);
	/* The entry is invisible now; a callback holding the old file may finish. */
	r=thermal_cooling_sysfs_remove(cooling);
	if(r){
		mutex_lock_uninterruptible(&thermal_governor_lock);
		mutex_lock_uninterruptible(&thermal_registry_lock);
		mutex_lock_uninterruptible(&cooling->lock);
		cooling->registered=true;
		cooling->unregistering=false;
		mutex_unlock(&cooling->lock);
		cooling->next=thermal_cooling_devices;
		thermal_cooling_devices=cooling;
		thermal_rebind_locked();
		mutex_unlock(&thermal_registry_lock);
		mutex_unlock(&thermal_governor_lock);
		return SETERR(r);
	}
	mutex_lock_uninterruptible(&cooling->lock);
	cooling->unregistering=false;
	mutex_unlock(&cooling->lock);
	return 0;
}

static thermal_sensor*thermal_sensor_get_internal(device*consumer,const char*name,unsigned index){
	of_phandle_args args;
	thermal_sensor*sensor;
	fdt tree;
	int r;
	if(unlikely(!consumer))EPRET(EINVAL);
	if(name){
		tree=of_node_get_fdt(&consumer->of);
		if(!tree)EPRET(ENODEV);
		r=fdt_stringlist_search(tree,consumer->of.node,"thermal-sensor-names",name);
		if(r<0)EPRET(ENOENT);
		index=(unsigned)r;
	}
	if(index>INT_MAX)EPRET(EOVERFLOW);
	r=of_parse_phandle_with_args(&consumer->of,"thermal-sensors","#thermal-sensor-cells",(int)index,&args);
	if(r)EPRET(r);
	if(unlikely(args.args_count<0||args.args_count>1))EPRET(EINVAL);
	sensor=zalloc(sizeof(*sensor));
	if(!sensor)EPRET(ENOMEM);
	sensor->native=sensor_channel_get_of(&args);
	if(!sensor->native){
		r=errno?:EPROBE_DEFER;
		free(sensor);
		EPRET(r);
	}
	sensor->consumer=consumer;
	return sensor;
}

thermal_sensor*thermal_sensor_get(device*consumer,const char*name){
	return thermal_sensor_get_internal(consumer,name,0);
}

thermal_sensor*thermal_sensor_get_index(device*consumer,unsigned index){
	return thermal_sensor_get_internal(consumer,NULL,index);
}

void thermal_sensor_put(thermal_sensor*sensor){
	if(!sensor)return;
	if(sensor->native)sensor_channel_put(sensor->native);
	free(sensor);
}

int thermal_sensor_get_temp(thermal_sensor*sensor,int*millidegrees){
	if(unlikely(!sensor||!millidegrees))RET(EINVAL);
	if(!sensor->native)RET(ENODEV);
	return sensor_channel_read_scaled(sensor->native,-3,millidegrees);
}

int thermal_sensor_set_high_trip(thermal_sensor*sensor,int millidegrees){
	if(unlikely(!sensor))RET(EINVAL);
	if(!sensor->native)RET(ENODEV);
	return sensor_channel_set_thresholds(sensor->native,INT64_MIN,
		(int64_t)millidegrees*1000,0);
}
