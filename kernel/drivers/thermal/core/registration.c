/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Thermal provider registration, governor worker and sensor handles. */

#define TAG "thermal"
#include "thermal-core.h"

static void thermal_governor_poll(void){
	thermal_cooling_device*cooling;
	unsigned delay=UINT_MAX,zone_delay,target;
	int r;
	for(cooling=thermal_cooling_devices;cooling;cooling=cooling->next){
		cooling->governor_mapped=false;
		cooling->governor_valid=false;
		cooling->governor_failed=false;
		cooling->governor_target=0;
		r=thermal_cooling_get_cur_state(cooling,&cooling->governor_current);
		if(r)cooling->governor_failed=true;
	}
	for(thermal_zone*zone=thermal_zones;zone;zone=zone->next){
		zone_delay=thermal_update_zone(zone);
		if(zone_delay)delay=MIN(delay,zone_delay);
	}
	for(cooling=thermal_cooling_devices;cooling;cooling=cooling->next){
		if(!cooling->governor_mapped||!cooling->governor_valid||cooling->governor_failed)continue;
		target=cooling->governor_target;
		if(target<cooling->governor_current)target=MAX(target,cooling->governor_current-1U);
		if(target==cooling->governor_current)continue;
		r=thermal_cooling_set_cur_state(cooling,target);
		if(r)log_warn("failed to set cooling device %s to state %u: %s",cooling->name,target,strerror(r));
	}
	if(delay==UINT_MAX)delay=THERMAL_POLL_DEFAULT_MS;
	task_msleep(delay);
}

static int thermal_governor_worker(void*arg){
	(void)arg;
	while(!__atomic_load_n(&thermal_worker_stop,__ATOMIC_ACQUIRE))thermal_governor_poll();
	return 0;
}

static int thermal_worker_stop_locked(void){
	task*worker;
	int r;
	if(!(worker=thermal_worker)||!sched_is_enabled())return 0;
	__atomic_store_n(&thermal_worker_stop,true,__ATOMIC_RELEASE);
	(void)task_wake(worker);
	do{
		r=task_join(worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	thermal_worker=NULL;
	return 0;
}

static int thermal_worker_start_locked(void){
	task*worker;
	int r;
	if(thermal_worker||!thermal_any_runnable_zone())return 0;
	__atomic_store_n(&thermal_worker_stop,false,__ATOMIC_RELEASE);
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
	thermal_rebind_locked();
	if((r=thermal_worker_start_locked())!=0)log_warn("failed to start governor: %s",strerror(r));
}

int thermal_device_register(thermal_device*thermal){
	thermal_device*it;
	int r;
	if(
		unlikely(
			!thermal||!thermal->name||!thermal->name[0]||!thermal->dev||!thermal->ops||!thermal->ops->get_temp||
			!thermal->channels||thermal->channel_base>UINT_MAX-thermal->channels
		)
	)RET(EINVAL);
	if((r=thermal_lock(&thermal_registry_lock))!=0)return SETERR(r);
	for(it=thermal_devices;it;it=it->next)
		if(it==thermal||it->dev==thermal->dev||!strcmp(it->name,thermal->name))break;
	if(it){
		mutex_unlock(&thermal_registry_lock);
		RET(EEXIST);
	}
	if((r=thermal_worker_stop_locked())!=0){
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	if((r=thermal_parse_tree_locked(thermal->dev))!=0){
		(void)thermal_worker_start_locked();
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	mutex_init(&thermal->lock,thermal->name);
	thermal->users=0;
	thermal->unregistering=false;
	thermal->next=thermal_devices;
	thermal_devices=thermal;
	thermal->registered=true;
	thermal_registry_changed_locked();
	mutex_unlock(&thermal_registry_lock);
	return 0;
}

int thermal_device_unregister(thermal_device*thermal){
	thermal_device**at;
	int r;
	if(unlikely(!thermal))RET(EINVAL);
	if((r=thermal_lock(&thermal_registry_lock))!=0)return SETERR(r);
	for(at=&thermal_devices;*at&&*at!=thermal;at=&(*at)->next);
	if(!*at){
		mutex_unlock(&thermal_registry_lock);
		RET(ENOENT);
	}
	if((r=thermal_lock(&thermal->lock))!=0){
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	thermal->unregistering=true;
	mutex_unlock(&thermal->lock);
	if((r=thermal_worker_stop_locked())!=0){
		mutex_lock_uninterruptible(&thermal->lock);
		thermal->unregistering=false;
		mutex_unlock(&thermal->lock);
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	thermal_rebind_locked();
	if(__atomic_load_n(&thermal->users,__ATOMIC_ACQUIRE)){
		mutex_lock_uninterruptible(&thermal->lock);
		thermal->unregistering=false;
		mutex_unlock(&thermal->lock);
		thermal_registry_changed_locked();
		mutex_unlock(&thermal_registry_lock);
		return SETERR(EBUSY);
	}
	*at=thermal->next;
	thermal->next=NULL;
	mutex_lock_uninterruptible(&thermal->lock);
	thermal->registered=false;
	thermal->unregistering=false;
	mutex_unlock(&thermal->lock);
	if((r=thermal_worker_start_locked())!=0)
		log_warn("failed to restart governor after provider removal: %s",strerror(r));
	mutex_unlock(&thermal_registry_lock);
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
	if((r=thermal_worker_stop_locked())!=0){
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	if((r=thermal_parse_tree_locked(cooling->dev))!=0){
		(void)thermal_worker_start_locked();
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	mutex_init(&cooling->lock,cooling->name);
	cooling->users=0;
	cooling->unregistering=false;
	cooling->registered=true;
	if(
		(r=thermal_cooling_get_max_state(cooling,&maximum))!=0||
		(r=thermal_cooling_get_cur_state(cooling,&current))!=0||current>maximum
	){
		cooling->registered=false;
		(void)thermal_worker_start_locked();
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r?:ERANGE);
	}
	cooling->next=thermal_cooling_devices;
	thermal_cooling_devices=cooling;
	thermal_registry_changed_locked();
	mutex_unlock(&thermal_registry_lock);
	return 0;
}

int thermal_cooling_device_unregister(thermal_cooling_device*cooling){
	thermal_cooling_device**at;
	int r;
	if(unlikely(!cooling))RET(EINVAL);
	if((r=thermal_lock(&thermal_registry_lock))!=0)return SETERR(r);
	for(at=&thermal_cooling_devices;*at&&*at!=cooling;at=&(*at)->next);
	if(!*at){
		mutex_unlock(&thermal_registry_lock);
		RET(ENOENT);
	}
	if((r=thermal_lock(&cooling->lock))!=0){
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	cooling->unregistering=true;
	mutex_unlock(&cooling->lock);
	if((r=thermal_worker_stop_locked())!=0){
		mutex_lock_uninterruptible(&cooling->lock);
		cooling->unregistering=false;
		mutex_unlock(&cooling->lock);
		mutex_unlock(&thermal_registry_lock);
		return SETERR(r);
	}
	thermal_rebind_locked();
	if(__atomic_load_n(&cooling->users,__ATOMIC_ACQUIRE)){
		mutex_lock_uninterruptible(&cooling->lock);
		cooling->unregistering=false;
		mutex_unlock(&cooling->lock);
		thermal_registry_changed_locked();
		mutex_unlock(&thermal_registry_lock);
		return SETERR(EBUSY);
	}
	*at=cooling->next;
	cooling->next=NULL;
	mutex_lock_uninterruptible(&cooling->lock);
	cooling->registered=false;
	cooling->unregistering=false;
	mutex_unlock(&cooling->lock);
	if((r=thermal_worker_start_locked())!=0)
		log_warn("failed to restart governor after cooling removal: %s",strerror(r));
	mutex_unlock(&thermal_registry_lock);
	return 0;
}

static thermal_sensor*thermal_sensor_get_internal(device*consumer,const char*name,unsigned index){
	of_phandle_args args;
	thermal_device*thermal;
	thermal_sensor*sensor;
	uint32_t channel;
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
	if((r=thermal_lock(&thermal_registry_lock))!=0)EPRET(r);
	for(thermal=thermal_devices;thermal;thermal=thermal->next)
		if(thermal->registered&&!thermal->unregistering&&thermal_same_provider(thermal->dev,of_node_get_fdt(&args.node),args.node.node))break;
	if(!thermal){
		mutex_unlock(&thermal_registry_lock);
		EPRET(EPROBE_DEFER);
	}
	channel=args.args_count?args.args[0]:thermal->channel_base;
	if(channel<thermal->channel_base||channel>=thermal->channel_base+thermal->channels){
		mutex_unlock(&thermal_registry_lock);
		EPRET(ERANGE);
	}
	sensor=zalloc(sizeof(*sensor));
	if(unlikely(!sensor)){
		mutex_unlock(&thermal_registry_lock);
		EPRET(ENOMEM);
	}
	thermal_ref_get(&thermal->users);
	mutex_unlock(&thermal_registry_lock);
	sensor->thermal=thermal;
	sensor->consumer=consumer;
	sensor->channel=channel;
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
	if(sensor->thermal)thermal_ref_put(&sensor->thermal->users);
	free(sensor);
}

int thermal_sensor_get_temp(thermal_sensor*sensor,int*millidegrees){
	if(unlikely(!sensor||!sensor->thermal||!millidegrees))RET(EINVAL);
	return thermal_device_get_temp_locked(sensor->thermal,sensor->channel,millidegrees);
}

int thermal_sensor_set_high_trip(thermal_sensor*sensor,int millidegrees){
	if(unlikely(!sensor||!sensor->thermal))RET(EINVAL);
	return thermal_device_set_trip_locked(sensor->thermal,sensor->channel,millidegrees);
}
