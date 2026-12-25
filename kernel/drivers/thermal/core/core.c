/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic thermal providers, OF cooling maps and a step-wise governor. */

#define TAG "thermal"
#include "thermal-core.h"
#include <kernel/core/boot.h>
#include <kernel/power/charger-mode.h>
#include<kernel/core/of.h>

mutex thermal_registry_lock=mutex_initiator("thermal-registry");
thermal_cooling_device*thermal_cooling_devices;
thermal_zone*thermal_zones;
thermal_tree*thermal_trees;
task*thermal_worker;
static int(*thermal_parse_test_hook)(thermal_zone*);
static void(*thermal_rebind_test_hook)(uint64_t);
static uint64_t thermal_rebind_generation;
static uint64_t thermal_rebind_completed_generation;
static uint64_t thermal_read_warn_at;
static void thermal_release_zone_bindings_locked(thermal_zone*zone);
static void thermal_release_bindings_locked(void);

void thermal_parse_test_set_hook(int(*hook)(thermal_zone*)){
	thermal_parse_test_hook=hook;
}

void thermal_rebind_test_set_hook(void(*hook)(uint64_t)){
	__atomic_store_n(&thermal_rebind_test_hook,hook,__ATOMIC_RELEASE);
}

void thermal_rebind_test_generation_bump(void){
	__atomic_add_fetch(&thermal_rebind_generation,1,__ATOMIC_ACQ_REL);
}

uint64_t thermal_rebind_test_generation(void){
	return __atomic_load_n(&thermal_rebind_generation,__ATOMIC_ACQUIRE);
}

uint64_t thermal_rebind_test_completed_generation(void){
	return __atomic_load_n(&thermal_rebind_completed_generation,__ATOMIC_ACQUIRE);
}

int thermal_lock(mutex*lock){
	int r=mutex_lock(lock);
	if(r==EINTR)return EAGAIN;
	return r;
}

void thermal_ref_get(unsigned*users){
	__atomic_add_fetch(users,1U,__ATOMIC_RELAXED);
}

void thermal_ref_put(unsigned*users){
	unsigned value=__atomic_load_n(users,__ATOMIC_RELAXED);
	while(value)
		if(__atomic_compare_exchange_n(users,&value,value-1U,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED))break;
}

bool thermal_same_provider(device*dev,fdt tree,int node){
	return dev&&of_node_get_fdt(&dev->of)==tree&&dev->of.node==node;
}

static thermal_trip_type thermal_trip_type_parse(const char*type){
	if(!type)return THERMAL_TRIP_UNKNOWN;
	if(!strcmp(type,"active"))return THERMAL_TRIP_ACTIVE;
	if(!strcmp(type,"passive"))return THERMAL_TRIP_PASSIVE;
	if(!strcmp(type,"hot"))return THERMAL_TRIP_HOT;
	if(!strcmp(type,"critical"))return THERMAL_TRIP_CRITICAL;
	return THERMAL_TRIP_UNKNOWN;
}

static void thermal_zone_free(thermal_zone*zone){
	if(!zone)return;
	free(zone->maps);
	free(zone->trips);
	free(zone);
}

static void thermal_zone_list_discard(thermal_zone*zones){
	while(zones){
		thermal_zone*next=zones->next;
		/* Retirement drains callbacks before the zone storage is released. */
		if(!thermal_zone_sysfs_remove(zones))thermal_zone_free(zones);
		zones=next;
	}
}

static thermal_tree*thermal_tree_find_locked(fdt tree){
	for(thermal_tree*parsed=thermal_trees;parsed;parsed=parsed->next)
		if(parsed->tree==tree)return parsed;
	return NULL;
}

void thermal_tree_release_locked(fdt tree){
	thermal_tree*parsed=thermal_tree_find_locked(tree);
	thermal_tree**tree_link;
	thermal_zone**zone_link;
	thermal_zone*discard=NULL;
	if(!parsed)return;
	for(zone_link=&thermal_zones;*zone_link;){
		thermal_zone*zone=*zone_link;
		if(zone->tree!=tree){
			zone_link=&zone->next;
			continue;
		}
		thermal_release_zone_bindings_locked(zone);
		*zone_link=zone->next;
		zone->next=discard;
		discard=zone;
	}
	for(tree_link=&thermal_trees;*tree_link&&*tree_link!=parsed;
		tree_link=&(*tree_link)->next);
	if(*tree_link)*tree_link=parsed->next;
	free(parsed);
	mutex_unlock(&thermal_registry_lock);
	thermal_zone_list_discard(discard);
	mutex_lock_uninterruptible(&thermal_registry_lock);
}

static int thermal_zone_parse_trips(thermal_zone*zone,fdt*holder){
	of_node trip_node;
	const char*type;
	uint32_t value;
	int trips,trip,len,count=0;
	if(unlikely(!zone||!zone->tree||!holder))return EINVAL;
	trips=of_subnode_offset(zone->tree,zone->node,"trips");
	if(trips<0)return 0;
	fdt_for_each_subnode(trip,zone->tree,trips)
		if(fdt_is_enabled(zone->tree,trip))count++;
	if(!count)return 0;
	if((size_t)count>SIZE_MAX/sizeof(*zone->trips))return ENOMEM;
	zone->trips=zalloc((size_t)count*sizeof(*zone->trips));
	if(!zone->trips)return ENOMEM;
	fdt_for_each_subnode(trip,zone->tree,trips){
		thermal_trip*entry;
		if(!fdt_is_enabled(zone->tree,trip))continue;
		if(fdt_getprop_u32(zone->tree,trip,"temperature",0,&value)<0)
			continue;
		entry=&zone->trips[zone->trip_count];
		entry->node=trip;
		entry->temperature=(int32_t)value;
		entry->hysteresis=0;
		trip_node=(of_node){.fdt=holder,.node=trip};
		if(of_read_u32(&trip_node,"hysteresis",&value)==0){
			if(value>INT_MAX)continue;
			entry->hysteresis=(int)value;
		}
		type=fdt_getprop(zone->tree,trip,"type",&len);
		if(!type||len<=0||!memchr(type,0,(size_t)len))
			entry->type=THERMAL_TRIP_UNKNOWN;
		else entry->type=thermal_trip_type_parse(type);
		zone->trip_count++;
	}
	return 0;
}

static int thermal_zone_find_trip(thermal_zone*zone,int node){
	for(unsigned i=0;i<zone->trip_count;i++)
		if(zone->trips[i].node==node)return (int)i;
	return -1;
}

static int thermal_zone_count_maps(thermal_zone*zone,fdt*holder,int maps){
	of_node map_node;
	int map,count,total=0;
	fdt_for_each_subnode(map,zone->tree,maps){
		if(!fdt_is_enabled(zone->tree,map))continue;
		map_node=(of_node){.fdt=holder,.node=map};
		count=of_count_phandle_with_args(&map_node,"cooling-device","#cooling-cells");
		if(count<=0)continue;
		if(total>INT_MAX-count)return EOVERFLOW;
		total+=count;
	}
	return total;
}

static int thermal_zone_parse_maps(thermal_zone*zone,fdt*holder){
	of_phandle_args trip_args,cooling_args;
	of_node map_node;
	thermal_map*entry;
	int maps,map,count,total,r,trip;
	if(unlikely(!zone||!holder))return EINVAL;
	maps=of_subnode_offset(zone->tree,zone->node,"cooling-maps");
	if(maps<0||!zone->trip_count)return 0;
	total=thermal_zone_count_maps(zone,holder,maps);
	if(total<0)return total;
	if(!total)return 0;
	if((size_t)total>SIZE_MAX/sizeof(*zone->maps))return ENOMEM;
	zone->maps=zalloc((size_t)total*sizeof(*zone->maps));
	if(!zone->maps)return ENOMEM;
	fdt_for_each_subnode(map,zone->tree,maps){
		if(!fdt_is_enabled(zone->tree,map))continue;
		map_node=(of_node){.fdt=holder,.node=map};
		if(of_parse_phandle_with_fixed_args(&map_node,"trip",0,0,&trip_args)!=0)continue;
		trip=thermal_zone_find_trip(zone,trip_args.node.node);
		if(trip<0)continue;
		count=of_count_phandle_with_args(&map_node,"cooling-device","#cooling-cells");
		if(count<=0)continue;
		for(int i=0;i<count;i++){
			r=of_parse_phandle_with_args(&map_node,"cooling-device","#cooling-cells",i,&cooling_args);
			if(r||cooling_args.args_count!=2)continue;
			entry=&zone->maps[zone->map_count++];
			entry->node=map;
			entry->cooling_node=cooling_args.node.node;
			entry->trip=(unsigned)trip;
			entry->lower=cooling_args.args[0];
			entry->upper=cooling_args.args[1];
		}
	}
	return 0;
}

static int thermal_zone_parse(fdt tree,fdt*holder,int node,thermal_zone**out){
	of_phandle_args sensor;
	of_node zone_node;
	thermal_zone*zone;
	uint32_t value;
	int len,r;
	if(unlikely(!tree||!holder||node<0||!out))return EINVAL;
	*out=NULL;
	zone_node=(of_node){.fdt=holder,.node=node};
	if((r=of_parse_phandle_with_args(&zone_node,"thermal-sensors","#thermal-sensor-cells",0,&sensor))!=0)return r;
	if (!of_is_enabled(&sensor.node))
		return ENODEV;
	if(sensor.args_count<0||sensor.args_count>1)return EINVAL;
	zone=zalloc(sizeof(*zone));
	if(unlikely(!zone))return ENOMEM;
	zone->tree=tree;
	zone->node=node;
	zone->sensor_node=sensor.node.node;
	mutex_init(&zone->trip_lock,"thermal-zone-trips");
	zone->sensor_has_channel=sensor.args_count==1;
	if(zone->sensor_has_channel)zone->sensor_channel=sensor.args[0];
	zone->name=fdt_get_name(tree,node,&len);
	zone->tracks_low=of_read_bool(&zone_node,"tracks-low");
	zone->tracks_low_from_dt=zone->tracks_low;
	if(!zone->name||len<=0)zone->name="unnamed";
	if(of_read_u32(&zone_node,"polling-delay",&value)==0)
		zone->polling_delay_ms=value;
	if(of_read_u32(&zone_node,"polling-delay-passive",&value)==0)
		zone->passive_delay_ms=value;
	if((r=thermal_zone_parse_trips(zone,holder))!=0||(r=thermal_zone_parse_maps(zone,holder))!=0){
		thermal_zone_free(zone);
		return r;
	}
	*out=zone;
	return 0;
}

int thermal_parse_tree_locked(device*dev){
	thermal_zone*local=NULL,*zone,*tail=NULL;
	thermal_tree*parsed;
	fdt*holder;
	fdt tree;
	int zones_node,node,r;
	if(unlikely(!dev||!(holder=dev->of.fdt)||(tree=*holder)==NULL))return ENODEV;
	for(parsed=thermal_trees;parsed;parsed=parsed->next)
		if(parsed->tree==tree)return 0;
	parsed=zalloc(sizeof(*parsed));
	if(unlikely(!parsed))return ENOMEM;
	parsed->tree=tree;
	parsed->holder=holder;
	zones_node=of_path_offset(tree,"/thermal-zones");
	if(zones_node<0)zones_node=of_path_offset(tree,"/soc/thermal-zones");
	if(zones_node>=0)fdt_for_each_subnode(node,tree,zones_node){
		if(!fdt_is_enabled(tree,node))continue;
		r=thermal_zone_parse(tree,holder,node,&zone);
		if(r==ENOENT||r==EINVAL||r==ENODEV)continue;
		if(r)goto discard;
		if(!local)local=zone;
		else tail->next=zone;
		tail=zone;
	}
	r=0;
	for(zone=local;zone;zone=zone->next)
		if((r=thermal_zone_sysfs_add(zone))!=0)break;
		else if(thermal_parse_test_hook&&(r=thermal_parse_test_hook(zone))!=0)break;
	if(r)goto discard;
	if(tail){
		tail->next=thermal_zones;
		thermal_zones=local;
	}
	parsed->next=thermal_trees;
	thermal_trees=parsed;
	return 0;
discard:
	/* Zone reads take the registry lock, so drain them without it. */
	mutex_unlock(&thermal_registry_lock);
	thermal_zone_list_discard(local);
	mutex_lock_uninterruptible(&thermal_registry_lock);
	free(parsed);
	return r;
}

int thermal_cooling_get_max_state(thermal_cooling_device*cooling,unsigned*state){
	int r;
	if(unlikely(!cooling||!state))return EINVAL;
	if((r=thermal_lock(&cooling->lock))!=0)return r;
	if(!cooling->registered||cooling->unregistering)r=ENODEV;
	else r=cooling->ops->get_max_state(cooling,state);
	mutex_unlock(&cooling->lock);
	return r;
}

int thermal_cooling_get_cur_state(thermal_cooling_device*cooling,unsigned*state){
	int r;
	if(unlikely(!cooling||!state))return EINVAL;
	if((r=thermal_lock(&cooling->lock))!=0)return r;
	if(!cooling->registered||cooling->unregistering)r=ENODEV;
	else r=cooling->ops->get_cur_state(cooling,state);
	mutex_unlock(&cooling->lock);
	return r;
}

int thermal_cooling_set_cur_state(thermal_cooling_device*cooling,unsigned state){
	unsigned maximum;
	int r;
	if(unlikely(!cooling))return EINVAL;
	if((r=thermal_lock(&cooling->lock))!=0)return r;
	if(!cooling->registered||cooling->unregistering)r=ENODEV;
	else if((r=cooling->ops->get_max_state(cooling,&maximum))==0){
		if(state>maximum)r=ERANGE;
		else r=cooling->ops->set_cur_state(cooling,state);
	}
	mutex_unlock(&cooling->lock);
	return r;
}

static void thermal_release_zone_bindings_locked(thermal_zone*zone){
	if(zone->native_sensor){
		sensor_channel_put(zone->native_sensor);
		zone->native_sensor=NULL;
	}
	for(unsigned i=0;i<zone->map_count;i++){
		thermal_map*map=&zone->maps[i];
		if(map->cooling)thermal_ref_put(&map->cooling->users);
		map->cooling=NULL;
	}
}

static void thermal_release_bindings_locked(void){
	for(thermal_zone*zone=thermal_zones;zone;zone=zone->next)
		thermal_release_zone_bindings_locked(zone);
}

int thermal_resolve_limits(
	uint32_t lower,uint32_t upper,unsigned maximum,
	unsigned*out_lower,unsigned*out_upper
){
	if(!out_lower||!out_upper||maximum>THERMAL_MAX_LIMIT)return EINVAL;
	if(lower==THERMAL_NO_LIMIT)lower=0;
	else if(lower>=THERMAL_MAX_LIMIT-maximum)
		lower=maximum-(THERMAL_MAX_LIMIT-lower);
	if(upper==THERMAL_NO_LIMIT)upper=maximum;
	else if(upper>=THERMAL_MAX_LIMIT-maximum)
		upper=maximum-(THERMAL_MAX_LIMIT-upper);
	*out_lower=lower;
	*out_upper=upper;
	if(lower>upper||upper>maximum)return EINVAL;
	return 0;
}

void thermal_rebind_locked(void){
	thermal_release_bindings_locked();
	for(thermal_zone*zone=thermal_zones;zone;zone=zone->next){
		of_phandle_args args={
			.node=(of_node){.fdt=&zone->tree,.node=zone->sensor_node},
			.args_count=zone->sensor_has_channel,
		};
		if(zone->sensor_has_channel)args.args[0]=zone->sensor_channel;
		zone->native_sensor=sensor_channel_get_of_registered(&args);
		zone->tracks_low=zone->tracks_low_from_dt;
		if(zone->native_sensor){
			struct sensor_device*sensor=sensor_channel_device(zone->native_sensor);
			thermal_device*thermal=sensor&&sensor->thermal_bridge?sensor->private:NULL;
			unsigned channel=zone->sensor_has_channel?
				zone->sensor_channel:thermal?thermal->channel_base:0;
			if(thermal&&thermal->ops&&thermal->ops->tracks_low&&
				channel>=thermal->channel_base&&
				channel-thermal->channel_base<thermal->channels&&
				thermal->ops->tracks_low(thermal,channel))
				zone->tracks_low=true;
		}
		for(unsigned i=0;i<zone->map_count;i++){
			thermal_map*map=&zone->maps[i];
			for(thermal_cooling_device*cooling=thermal_cooling_devices;cooling;cooling=cooling->next){
				unsigned maximum,lower=0,upper=0;
				if(!cooling->registered||cooling->unregistering||!thermal_same_provider(cooling->dev,zone->tree,map->cooling_node))continue;
				if(thermal_cooling_get_max_state(cooling,&maximum)!=0)
					break;
				if(thermal_resolve_limits(
					map->lower,map->upper,maximum,&lower,&upper
				)!=0){
					if(!map->limits_warned){
						log_warn(
							"zone %s has invalid cooling limits %u..%u for %s (max %u)",
							zone->name,
							lower,
							upper,
							cooling->name,
							maximum
						);
						map->limits_warned=true;
					}
					break;
				}
				map->resolved_lower=lower;
				map->resolved_upper=upper;
				map->cooling=cooling;
				thermal_ref_get(&cooling->users);
				break;
			}
		}
	}
	uint64_t generation=__atomic_load_n(&thermal_rebind_generation,__ATOMIC_ACQUIRE);
	__atomic_store_n(&thermal_rebind_completed_generation,generation,__ATOMIC_RELEASE);
	void(*hook)(uint64_t)=__atomic_load_n(&thermal_rebind_test_hook,__ATOMIC_ACQUIRE);
	if(hook)hook(generation);
}

static bool thermal_update_trip(thermal_trip*trip,int temperature,bool low){
	int64_t clear;
	if(low){
		if(temperature<=trip->temperature)trip->tripped=true;
		else if((int64_t)temperature>(int64_t)trip->temperature+trip->hysteresis)trip->tripped=false;
		return trip->tripped;
	}
	if(temperature>=trip->temperature)trip->tripped=true;
	else{
		clear=(int64_t)trip->temperature-trip->hysteresis;
		if((int64_t)temperature<clear)trip->tripped=false;
	}
	return trip->tripped;
}

static bool thermal_zone_arm_trips(thermal_zone*zone){
	int64_t low=INT64_MIN,high=INT64_MAX;
	int r;
	if(!zone->trip_count)return true;
	for(unsigned i=0;i<zone->trip_count;i++){
		const thermal_trip*trip=&zone->trips[i];
		if(zone->tracks_low){
			if(trip->tripped)
				high=MIN(high,((int64_t)trip->temperature+trip->hysteresis+1)*1000);
			else low=MAX(low,(int64_t)trip->temperature*1000);
		}else{
			if(trip->tripped)
				low=MAX(low,((int64_t)trip->temperature-trip->hysteresis-1)*1000);
			else high=MIN(high,(int64_t)trip->temperature*1000);
		}
	}
	r=sensor_channel_set_thresholds(zone->native_sensor,low,high,0);
	return !r;
}

unsigned thermal_update_zone(thermal_zone*zone){
	bool passive=false,armed;
	int temperature,r;
	unsigned delay;
	uint64_t now=timer_read_milliseconds();
	if(!zone->native_sensor)return 0;
	for(unsigned i=0;i<zone->map_count;i++)if(zone->maps[i].cooling)
		zone->maps[i].cooling->governor_mapped=true;
	if(zone->read_error_reported&&now<zone->retry_at){
		for(unsigned i=0;i<zone->map_count;i++)if(zone->maps[i].cooling)
			zone->maps[i].cooling->governor_unread=true;
		return (unsigned)(zone->retry_at-now);
	}
	r=sensor_channel_read_scaled(zone->native_sensor,-3,&temperature);
	if(r){
failed:
		for(unsigned i=0;i<zone->map_count;i++)if(zone->maps[i].cooling)
			zone->maps[i].cooling->governor_unread=true;
		if(!zone->read_error_reported){
			if(now>=thermal_read_warn_at){
				log_warn("failed to read zone %s: %s",zone->name,strerror(r));
				thermal_read_warn_at=now+THERMAL_READ_WARN_MS;
			}
			zone->read_error_reported=true;
		}
		delay=MAX(zone->polling_delay_ms,THERMAL_POLL_DEFAULT_MS);
		zone->retry_delay_ms=MIN(MAX(delay,zone->retry_delay_ms*2U),THERMAL_RETRY_MAX_MS);
		zone->retry_at=timer_read_milliseconds()+zone->retry_delay_ms;
		return zone->retry_delay_ms;
	}
	zone->read_error_reported=false;
	zone->retry_delay_ms=0;
	mutex_lock_uninterruptible(&zone->trip_lock);
	for(unsigned i=0;i<zone->trip_count;i++){
		thermal_trip*trip=&zone->trips[i];
		bool was_tripped=trip->tripped;
		bool active=thermal_update_trip(trip,temperature,zone->tracks_low);
		if(active!=was_tripped){
			const char*type;
			type="unknown";
			switch(trip->type){
			case THERMAL_TRIP_ACTIVE:type="active";break;
			case THERMAL_TRIP_PASSIVE:type="passive";break;
			case THERMAL_TRIP_HOT:type="hot";break;
			case THERMAL_TRIP_CRITICAL:type="critical";break;
			default:break;
			}
			thermal_zone_bus_event(zone,i,active,temperature,type);
		}
		if(active&&trip->type==THERMAL_TRIP_PASSIVE)passive=true;
		if(active&&trip->type==THERMAL_TRIP_CRITICAL){
			if (kernel_charger_mode())
				charger_mode_thermal_trip();
			if(!trip->critical_reported){
				log_crit("zone %s reached critical temperature: %d mC",zone->name,temperature);
				trip->critical_reported=true;
			}
		}else if(!active)trip->critical_reported=false;
	}
	for(unsigned i=0;i<zone->map_count;i++){
		thermal_map*map=&zone->maps[i];
		thermal_cooling_device*cooling=map->cooling;
		unsigned target;
		if(!cooling)continue;
		cooling->governor_valid=true;
		if(!zone->trips[map->trip].tripped)continue;
		target=cooling->governor_current<map->resolved_upper?cooling->governor_current+1U:map->resolved_upper;
		target=MAX(target,map->resolved_lower);
		cooling->governor_target=MAX(cooling->governor_target,target);
	}
	armed=thermal_zone_arm_trips(zone);
	mutex_unlock(&zone->trip_lock);
	delay=passive&&zone->passive_delay_ms?zone->passive_delay_ms:zone->polling_delay_ms;
	if(delay)return delay;
	if(!passive&&armed)return 0;
	return THERMAL_POLL_DEFAULT_MS;
}
