/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Thermal zone and cooling-device objects on ipcbus. */

#define TAG "thermal-ipcbus"
#include"thermal-core.h"
#include<stdio.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>

#define THERMAL_ZONE_ROOT "/kernel/thermal/zone"
#define THERMAL_COOLING_ROOT "/kernel/thermal/cooling"
#define THERMAL_PATH_MAX 192U
#define THERMAL_OWNER_MAX 128U

struct thermal_zone_bus{
	thermal_zone*zone;
	spinlock lock;
	wait_queue wait;
	unsigned refs;
	uint64_t sequence;
	char path[THERMAL_PATH_MAX];
	ipcbus_kproperty*info;
	ipcbus_kproperty*temperature;
	ipcbus_kproperty*trips;
	ipcbus_kproperty*bindings;
	ipcbus_kmethod*set_trip;
	ipcbus_kchannel*events;
	bool removed;
};

struct thermal_cooling_bus{
	thermal_cooling_device*cooling;
	spinlock lock;
	wait_queue wait;
	unsigned refs;
	uint64_t sequence;
	char path[THERMAL_PATH_MAX];
	ipcbus_kproperty*info;
	ipcbus_kproperty*state;
	ipcbus_kmethod*set_state;
	ipcbus_kchannel*changed;
	bool removed;
};

struct thermal_index{
	char owner[THERMAL_OWNER_MAX];
	unsigned next;
	unsigned live;
	struct thermal_index*next_index;
};

static mutex thermal_bus_lock=mutex_initiator("thermal-ipcbus");
static mutex thermal_index_lock=mutex_initiator("thermal-ipcbus-index");
static ipcbus_collection thermal_zone_root;
static ipcbus_collection thermal_cooling_root;
static struct thermal_index*thermal_indexes;
static bool thermal_zone_root_ready;
static bool thermal_cooling_root_ready;

static int thermal_index_alloc(const char*owner,unsigned*index){
	struct thermal_index*entry;
	if(!owner||!owner[0]||strlen(owner)>=THERMAL_OWNER_MAX||!index)
		return EINVAL;
	mutex_lock_uninterruptible(&thermal_index_lock);
	for(entry=thermal_indexes;entry&&strcmp(entry->owner,owner);
	    entry=entry->next_index);
	if(!entry){
		if(!(entry=zalloc(sizeof(*entry)))){
			mutex_unlock(&thermal_index_lock);
			return ENOMEM;
		}
		strlcpy(entry->owner,owner,sizeof(entry->owner));
		entry->next_index=thermal_indexes;
		thermal_indexes=entry;
	}
	*index=entry->next++;
	entry->live++;
	mutex_unlock(&thermal_index_lock);
	return 0;
}

static void thermal_index_release(const char*owner){
	struct thermal_index**link,*entry;
	if(!owner||!owner[0])return;
	mutex_lock_uninterruptible(&thermal_index_lock);
	for(link=&thermal_indexes;*link&&strcmp((*link)->owner,owner);
	    link=&(*link)->next_index);
	entry=*link;
	if(entry&&entry->live&&!--entry->live){
		*link=entry->next_index;
		free(entry);
	}
	mutex_unlock(&thermal_index_lock);
}

static const char*thermal_zone_provider(thermal_zone*zone,char*owner,
	size_t size){
	device*dev=NULL;
	if(!zone||!owner||size<2)return NULL;
	if(zone->native_sensor){
		struct sensor_device*sensor=sensor_channel_device(zone->native_sensor);
		if(sensor)dev=sensor->dev;
	}
	if(!dev&&zone->tree&&zone->sensor_node>=0)
		dev=device_find_by_node(zone->tree,zone->sensor_node);
	if(dev&&dev->id[0])strlcpy(owner,dev->id,size);
	else snprintf(owner,size,"thermal-%s",zone->name?zone->name:"zone");
	return owner;
}

static struct thermal_zone_bus*thermal_zone_object(thermal_zone*zone){
	struct thermal_zone_bus*object;
	if(!zone)return NULL;
	object=__atomic_load_n(&zone->ipcbus,__ATOMIC_ACQUIRE);
	if(!object)return NULL;
	spinlock_lock(&object->lock);
	if(object->removed){
		spinlock_unlock(&object->lock);
		return NULL;
	}
	object->refs++;
	spinlock_unlock(&object->lock);
	return object;
}

static void thermal_zone_put(struct thermal_zone_bus*object){
	bool wake=false;
	if(!object)return;
	spinlock_lock(&object->lock);
	if(!--object->refs)wake=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->lock);
	if(wake)wait_queue_wake_all(&object->wait);
}

static struct thermal_cooling_bus*thermal_cooling_object(
	thermal_cooling_device*cooling){
	struct thermal_cooling_bus*object;
	if(!cooling)return NULL;
	object=__atomic_load_n(&cooling->ipcbus,__ATOMIC_ACQUIRE);
	if(!object)return NULL;
	spinlock_lock(&object->lock);
	if(object->removed){
		spinlock_unlock(&object->lock);
		return NULL;
	}
	object->refs++;
	spinlock_unlock(&object->lock);
	return object;
}

static void thermal_cooling_put(struct thermal_cooling_bus*object){
	bool wake=false;
	if(!object)return;
	spinlock_lock(&object->lock);
	if(!--object->refs)wake=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->lock);
	if(wake)wait_queue_wake_all(&object->wait);
}

static const char*thermal_object_path(thermal_zone*zone,
	thermal_cooling_device*cooling){
	struct thermal_zone_bus*zb;
	struct thermal_cooling_bus*cb;
	if(zone){
		zb=__atomic_load_n(&zone->ipcbus,__ATOMIC_ACQUIRE);
		return zb?zb->path:NULL;
	}
	if(cooling){
		cb=__atomic_load_n(&cooling->ipcbus,__ATOMIC_ACQUIRE);
		return cb?cb->path:NULL;
	}
	return NULL;
}

static int thermal_zone_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct thermal_zone_bus*object=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"type");
	ipcbus_write_string(w,object->zone->name?: "unnamed");
	ipcbus_write_key(w,"passive_delay_ms");
	ipcbus_write_int(w,object->zone->passive_delay_ms);
	ipcbus_write_key(w,"polling_delay_ms");
	ipcbus_write_int(w,object->zone->polling_delay_ms);
	ipcbus_write_map_end(w);
	return w->error;
}

static int thermal_zone_temperature_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct thermal_zone_bus*object=priv;
	thermal_zone*zone=object->zone;
	int temperature=0,r=ENODEV;
	(void)read;
	if((r=thermal_lock(&thermal_registry_lock))==0){
		if(zone->native_sensor)
			r=sensor_channel_read_scaled(zone->native_sensor,-3,&temperature);
		else r=ENODEV;
		mutex_unlock(&thermal_registry_lock);
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"value_mc");
	if(r)ipcbus_write_null(w);
	else ipcbus_write_int(w,temperature);
	ipcbus_write_key(w,"sample_ns");
	ipcbus_write_int(w,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_key(w,"error");ipcbus_write_int(w,r);
	ipcbus_write_map_end(w);
	return w->error;
}

static int thermal_zone_trips_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct thermal_zone_bus*object=priv;
	thermal_zone*zone=object->zone;
	(void)read;
	mutex_lock_uninterruptible(&zone->trip_lock);
	ipcbus_write_array_begin(w);
	for(unsigned i=0;i<zone->trip_count;i++){
		thermal_trip*trip=&zone->trips[i];
		const char*type;
		switch(trip->type){
			case THERMAL_TRIP_ACTIVE:type="active";break;
			case THERMAL_TRIP_PASSIVE:type="passive";break;
			case THERMAL_TRIP_HOT:type="hot";break;
			case THERMAL_TRIP_CRITICAL:type="critical";break;
			default:type="unknown";break;
		}
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"index");ipcbus_write_int(w,i);
		ipcbus_write_key(w,"type");ipcbus_write_string(w,type);
		ipcbus_write_key(w,"temperature_mc");
		ipcbus_write_int(w,trip->temperature);
		ipcbus_write_key(w,"hysteresis_mc");
		ipcbus_write_int(w,trip->hysteresis);
		ipcbus_write_key(w,"tripped");
		ipcbus_write_bool(w,trip->tripped);
		ipcbus_write_key(w,"writable");ipcbus_write_bool(w,false);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	mutex_unlock(&zone->trip_lock);
	return w->error;
}

static int thermal_zone_bindings_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct thermal_zone_bus*object=priv;
	thermal_zone*zone=object->zone;
	int r;
	(void)read;
	if((r=thermal_lock(&thermal_registry_lock)))return r;
	ipcbus_write_array_begin(w);
	for(unsigned i=0;i<zone->map_count;i++){
		thermal_map*map=&zone->maps[i];
		const char*path=thermal_object_path(NULL,map->cooling);
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"cooling");
		ipcbus_write_string(w,path?: "");
		ipcbus_write_key(w,"trip");ipcbus_write_int(w,map->trip);
		ipcbus_write_key(w,"lower");ipcbus_write_int(w,map->resolved_lower);
		ipcbus_write_key(w,"upper");ipcbus_write_int(w,map->resolved_upper);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	mutex_unlock(&thermal_registry_lock);
	return w->error;
}

static int thermal_zone_set_trip_method(ipcbus_kcall*call,void*priv){
	struct thermal_zone_bus*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t index,temperature,hysteresis;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"index")&&strcmp(key,"temperature_mc")&&
		    strcmp(key,"hysteresis_mc")))return -EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(request,"index"),&index)||index<0||
	   !ipcbus_view_int(ipcbus_view_get(request,"temperature_mc"),
		&temperature)||temperature<INT_MIN||temperature>INT_MAX||
	   !ipcbus_view_int(ipcbus_view_get(request,"hysteresis_mc"),
		&hysteresis)||hysteresis<0||hysteresis>INT_MAX)return -EINVAL;
	if((uint64_t)index>=object->zone->trip_count)return -ERANGE;
	return -EOPNOTSUPP;
}

void thermal_zone_bus_event(thermal_zone*zone,unsigned trip,bool rising,
	int temperature,const char*type){
	struct thermal_zone_bus*object=thermal_zone_object(zone);
	const void*data;
	size_t length;
	ipcbus_writer w;
	if(!object)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,MIN(__atomic_add_fetch(&object->sequence,1,
		__ATOMIC_ACQ_REL),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"zone");ipcbus_write_string(&w,object->path);
	ipcbus_write_key(&w,"zone_name");
	ipcbus_write_string(&w,object->zone->name?: "unnamed");
	ipcbus_write_key(&w,"trip");ipcbus_write_int(&w,trip);
	ipcbus_write_key(&w,"direction");
	ipcbus_write_string(&w,rising?"rising":"falling");
	ipcbus_write_key(&w,"trip_type");ipcbus_write_string(&w,type);
	ipcbus_write_key(&w,"temperature_mc");ipcbus_write_int(&w,temperature);
	ipcbus_write_key(&w,"monotonic_ns");
	ipcbus_write_int(&w,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_map_end(&w);
	if(!w.error&&!ipcbus_writer_finish(&w,&data,&length)&&object->events)
		(void)ipcbus_kchannel_send(object->events,data,length);
	ipcbus_writer_fini(&w);
	thermal_zone_put(object);
}

static void thermal_zone_bus_members_destroy(struct thermal_zone_bus*object){
	ipcbus_kchannel_destroy(object->events);object->events=NULL;
	ipcbus_kmethod_destroy(object->set_trip);object->set_trip=NULL;
	ipcbus_kproperty_destroy(object->bindings);object->bindings=NULL;
	ipcbus_kproperty_destroy(object->trips);object->trips=NULL;
	ipcbus_kproperty_destroy(object->temperature);object->temperature=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
}

int thermal_zone_bus_add(thermal_zone*zone){
	struct thermal_zone_bus*object=NULL;
	char owner[THERMAL_OWNER_MAX],base[THERMAL_PATH_MAX];
	unsigned index;
	int r;
	if(!zone||zone->ipcbus||!thermal_zone_provider(zone,owner,sizeof(owner)))
		return EINVAL;
	if((r=thermal_lock(&thermal_bus_lock)))return r;
	if(!thermal_zone_root_ready){
		if((r=ipcbus_collection_init(&thermal_zone_root,
		   THERMAL_ZONE_ROOT)))goto out;
		thermal_zone_root_ready=true;
	}
	if((r=thermal_index_alloc(owner,&index)))goto out;
	if((r=kobject_bus_path(base,sizeof(base),THERMAL_ZONE_ROOT,owner)))
		goto fail_index;
	if(!(object=zalloc(sizeof(*object)))){r=ENOMEM;goto fail_index;}
	object->zone=zone;
	object->refs=1;
	spinlock_init(&object->lock);
	object->wait=wait_queue_initiator("thermal-zone-ipcbus");
	if(snprintf(object->path,sizeof(object->path),"%s/zone%u",base,index)>=
	   (int)sizeof(object->path)){r=ENAMETOOLONG;goto fail;}
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,thermal_zone_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Temperature",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|IPCBUS_THERMAL_ONLY|0444,NULL,thermal_zone_temperature_read,
		object,&object->temperature);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Trips",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|IPCBUS_THERMAL_ONLY|0444,NULL,thermal_zone_trips_read,object,
		&object->trips);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"CoolingBindings",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,thermal_zone_bindings_read,
		object,&object->bindings);
	if(!r)r=ipcbus_kmethod_create_group(object->path,"SetTrip",0,0,0500,thermal_zone_set_trip_method,object,&object->set_trip);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,
		"Events",IPCBUS_SYSTEM_ONLY|IPCBUS_THERMAL_ONLY|0444,
		&object->events);
	if(!r)r=ipcbus_collection_add(&thermal_zone_root,object->path,index);
	if(r)goto fail;
	__atomic_store_n(&zone->ipcbus,object,__ATOMIC_RELEASE);
	mutex_unlock(&thermal_bus_lock);
	return 0;
fail:
	if(object){
		if(object->path[0])
			ipcbus_collection_remove(&thermal_zone_root,object->path);
		thermal_zone_bus_members_destroy(object);
		free(object);
	}
fail_index:
	thermal_index_release(owner);
out:
	mutex_unlock(&thermal_bus_lock);
	if(r)log_warn("thermal ipcbus: cannot publish %s: %s",
		zone->name?: "zone",strerror(r));
	return r;
}

void thermal_zone_bus_remove(thermal_zone*zone){
	struct thermal_zone_bus*object;
	char owner[THERMAL_OWNER_MAX];
	if(!zone)return;
	object=__atomic_exchange_n(&zone->ipcbus,NULL,__ATOMIC_ACQ_REL);
	if(!object)return;
	thermal_zone_provider(zone,owner,sizeof(owner));
	spinlock_lock(&object->lock);
	object->removed=true;
	spinlock_unlock(&object->lock);
	ipcbus_collection_remove(&thermal_zone_root,object->path);
	spinlock_lock(&object->lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->wait,
			&object->lock);
	spinlock_unlock(&object->lock);
	thermal_zone_bus_members_destroy(object);
	free(object);
	thermal_index_release(owner);
}

static int thermal_cooling_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct thermal_cooling_bus*object=priv;
	unsigned maximum;
	int r;
	(void)read;
	if((r=thermal_cooling_get_max_state(object->cooling,&maximum)))
		return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"type");
	ipcbus_write_string(w,object->cooling->name);
	ipcbus_write_key(w,"max_state");ipcbus_write_int(w,maximum);
	ipcbus_write_map_end(w);
	return w->error;
}

static int thermal_cooling_state_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct thermal_cooling_bus*object=priv;
	thermal_cooling_device*cooling=object->cooling;
	unsigned current=0,requested;
	int r;
	(void)read;
	if((r=thermal_cooling_get_cur_state(cooling,&current)))return r;
	requested=cooling->governor_target;
	if(cooling->policy_valid)requested=MAX(requested,cooling->policy_vote);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"current");ipcbus_write_int(w,current);
	ipcbus_write_key(w,"requested");ipcbus_write_int(w,requested);
	ipcbus_write_map_end(w);
	return w->error;
}

static int thermal_cooling_set_state_method(ipcbus_kcall*call,void*priv){
	struct thermal_cooling_bus*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t state;
	int r;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||strcmp(key,"state"))return -EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(request,"state"),&state)||state<0||
	   state>UINT_MAX)return -EINVAL;
	r=thermal_cooling_vote(object->cooling,(unsigned)state);
	return r?-r:0;
}

void thermal_cooling_bus_changed(thermal_cooling_device*cooling){
	struct thermal_cooling_bus*object=thermal_cooling_object(cooling);
	const void*data;
	size_t length;
	ipcbus_writer w;
	if(!object)return;
	ipcbus_writer_init(&w,NULL,0);
	if(!ipcbus_write_string(&w,"State")&&
	   !ipcbus_writer_finish(&w,&data,&length)&&object->changed)
		(void)ipcbus_kchannel_send(object->changed,data,length);
	ipcbus_writer_fini(&w);
	thermal_cooling_put(object);
}

static void thermal_cooling_bus_members_destroy(
	struct thermal_cooling_bus*object){
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kmethod_destroy(object->set_state);object->set_state=NULL;
	ipcbus_kproperty_destroy(object->state);object->state=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
}

int thermal_cooling_bus_add(thermal_cooling_device*cooling){
	struct thermal_cooling_bus*object=NULL;
	char base[THERMAL_PATH_MAX];
	unsigned index;
	int r;
	if(!cooling||cooling->ipcbus||!cooling->dev||!cooling->dev->id[0])
		return EINVAL;
	if((r=thermal_lock(&thermal_bus_lock)))return r;
	if(!thermal_cooling_root_ready){
		if((r=ipcbus_collection_init(&thermal_cooling_root,
		   THERMAL_COOLING_ROOT)))goto out;
		thermal_cooling_root_ready=true;
	}
	if((r=thermal_index_alloc(cooling->dev->id,&index)))goto out;
	if((r=kobject_bus_path(base,sizeof(base),THERMAL_COOLING_ROOT,
	   cooling->dev->id)))goto fail_index;
	if(!(object=zalloc(sizeof(*object)))){r=ENOMEM;goto fail_index;}
	object->cooling=cooling;
	object->refs=1;
	spinlock_init(&object->lock);
	object->wait=wait_queue_initiator("thermal-cooling-ipcbus");
	if(snprintf(object->path,sizeof(object->path),"%s/cooling%u",base,
	   index)>=(int)sizeof(object->path)){r=ENAMETOOLONG;goto fail;}
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,thermal_cooling_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"State",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,thermal_cooling_state_read,object,
		&object->state);
	if(!r)r=ipcbus_kmethod_create_service(object->path,"SetCooling","powerd",thermal_cooling_set_state_method,object,&object->set_state);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",0444,
		&object->changed);
	if(!r)r=ipcbus_collection_add(&thermal_cooling_root,object->path,index);
	if(r)goto fail;
	__atomic_store_n(&cooling->ipcbus,object,__ATOMIC_RELEASE);
	mutex_unlock(&thermal_bus_lock);
	return 0;
fail:
	if(object){
		if(object->path[0])
			ipcbus_collection_remove(&thermal_cooling_root,
				object->path);
		thermal_cooling_bus_members_destroy(object);
		free(object);
	}
fail_index:
	thermal_index_release(cooling->dev->id);
out:
	mutex_unlock(&thermal_bus_lock);
	if(r)log_warn("thermal ipcbus: cannot publish %s: %s",
		cooling->name?: "cooling",strerror(r));
	return r;
}

void thermal_cooling_bus_remove(thermal_cooling_device*cooling){
	struct thermal_cooling_bus*object;
	if(!cooling)return;
	object=__atomic_exchange_n(&cooling->ipcbus,NULL,__ATOMIC_ACQ_REL);
	if(!object)return;
	spinlock_lock(&object->lock);
	object->removed=true;
	spinlock_unlock(&object->lock);
	ipcbus_collection_remove(&thermal_cooling_root,object->path);
	spinlock_lock(&object->lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->wait,
			&object->lock);
	spinlock_unlock(&object->lock);
	thermal_cooling_bus_members_destroy(object);
	free(object);
	thermal_index_release(cooling->dev->id);
}
