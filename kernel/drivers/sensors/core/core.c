/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/core/system-state.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/sensors/sensor.h>
#include<kernel/sensors/thermal.h>

struct sensor_channel{
	struct sensor_device*sensor;
	struct sensor_core*core;
	struct device*consumer;
	unsigned int index;
	unsigned int refs;
};

struct sensor_watch{
	struct sensor_channel*channel;
	struct sensor_watch*next;
	struct sensor_watch_config config;
	sensor_watch_callback callback;
	void*private;
	task*task;
	spinlock lock;
	mutex update_lock;
	completion changed;
	unsigned int updates;
	unsigned int refs;
	bool cancelled;
	bool started;
	bool completed;
	bool published;
	bool caller_released;
	bool have_value;
	bool above;
};

typedef struct sensor_core{
	struct sensor_device*next;
	struct sensor_watch*watches;
	mutex ops_lock;
	mutex watch_lock;
	bool registered;
	bool unregistering;
	bool removed;
	unsigned int users;
	unsigned int calls;
	uint64_t generation;
	struct sensor_scale scales[];
}sensor_core;

static spinlock sensor_lock=spinlock_initiator;
#ifdef CONFIG_SELFTEST
static void (*sensor_watch_start_test_hook)(struct sensor_watch *);
static struct sensor_device *sensor_watch_start_test_target;
static void (*sensor_watch_complete_test_hook)(void);

void sensor_test_set_watch_start_hook(struct sensor_device *target,
				      void (*hook)(struct sensor_watch *))
{
	__atomic_store_n(&sensor_watch_start_test_target, target, __ATOMIC_RELAXED);
	__atomic_store_n(&sensor_watch_start_test_hook, hook, __ATOMIC_RELEASE);
}

void sensor_test_set_watch_complete_hook(void (*hook)(void))
{
	__atomic_store_n(&sensor_watch_complete_test_hook, hook, __ATOMIC_RELEASE);
}
#endif
static struct sensor_device*sensor_devices;
static void(*sensor_register_test_hook)(struct sensor_device*);

void sensor_test_set_register_hook(void(*hook)(struct sensor_device*)){
	__atomic_store_n(&sensor_register_test_hook,hook,__ATOMIC_RELEASE);
}

static bool sensor_valid(const struct sensor_device*sensor){
	unsigned int i;

	if(
		!sensor||!sensor->name||!*sensor->name||!sensor->dev||
		!sensor->ops||!sensor->channels||!sensor->nchannels
	)
		return false;
	if(sensor->nchannels>UINT16_MAX)
		return false;
	for(i=0;i<sensor->nchannels;i++){
		const struct sensor_channel_spec*channel=&sensor->channels[i];

		if(!(channel->flags&(SENSOR_CH_RAW|SENSOR_CH_PROCESSED)))
			return false;
		if(!channel->scale.num||!channel->scale.den)
			return false;
		if(!sensor->ops->read)
			return false;
		if(
			(channel->flags&SENSOR_CH_PROCESSED)&&!(channel->flags&SENSOR_CH_RAW)&&
			(channel->scale.num!=1||channel->scale.den!=1||channel->offset)
		)
			return false;
		if((channel->flags&SENSOR_CH_OUTPUT)&&!sensor->ops->write)
			return false;
	}
	return true;
}

static sensor_core*sensor_core_get(sensor_core*core){
	__atomic_add_fetch(&core->users,1,__ATOMIC_ACQ_REL);
	return core;
}

static void sensor_core_put(sensor_core*core){
	unsigned int old=__atomic_fetch_sub(&core->users,1,__ATOMIC_RELEASE);

	if(old==1)
		free(core);
}

int sensor_device_register(struct sensor_device*sensor){
	struct sensor_device*it;
	sensor_core*core;

	if(!sensor_valid(sensor))
		return EINVAL;
	core=zalloc(sizeof(*core)+sensor->nchannels*sizeof(*core->scales));
	if(!core)
		return ENOMEM;
	for(unsigned int i=0;i<sensor->nchannels;i++)
		core->scales[i]=sensor->channels[i].scale;
	core->users=1;
	core->calls=1;
	core->generation=1;
	mutex_init(&core->ops_lock,"sensor-ops");
	mutex_init(&core->watch_lock,"sensor-watches");
	spinlock_lock(&sensor_lock);
	for(it=sensor_devices;it;it=((sensor_core*)it->core)->next)
		if(it==sensor)
			break;
	if(it){
		spinlock_unlock(&sensor_lock);
		free(core);
		return EEXIST;
	}
	sensor->core=core;
	core->next=sensor_devices;
	sensor_devices=sensor;
	core->registered=true;
	spinlock_unlock(&sensor_lock);
	void(*hook)(struct sensor_device*)=
		__atomic_load_n(&sensor_register_test_hook,__ATOMIC_ACQUIRE);
	if(hook)hook(sensor);
	sensor_ipcbus_register(sensor);
	if(!sensor->thermal_bridge)thermal_native_sensor_changed(sensor->dev,true);
	__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
	return 0;
}

void sensor_device_unregister(struct sensor_device*sensor){
	sensor_core*core;
	struct sensor_device**at;

	if(!sensor)return;
	spinlock_lock(&sensor_lock);
	for(at=&sensor_devices;*at&&*at!=sensor;at=&((sensor_core*)(*at)->core)->next)
		;
	if(!*at){
		spinlock_unlock(&sensor_lock);
		return;
	}
	core=sensor->core;
	if(core->unregistering){
		sensor_core_get(core);
		spinlock_unlock(&sensor_lock);
		while(!__atomic_load_n(&core->removed,__ATOMIC_ACQUIRE))task_msleep(1);
		sensor_core_put(core);
		return;
	}
	core->registered=false;
	core->unregistering=true;
	for(struct sensor_watch*watch=core->watches;watch;watch=watch->next)
		complete(&watch->changed);
	spinlock_unlock(&sensor_lock);
	while(__atomic_load_n(&core->calls,__ATOMIC_ACQUIRE))
		task_msleep(1);
	if(!sensor->thermal_bridge)thermal_native_sensor_changed(sensor->dev,false);
	sensor_ipcbus_unregister(sensor);
	spinlock_lock(&sensor_lock);
	for(at=&sensor_devices;*at&&*at!=sensor;at=&((sensor_core*)(*at)->core)->next)
		;
	if(*at)*at=core->next;
	sensor->core=NULL;
	__atomic_store_n(&core->removed,true,__ATOMIC_RELEASE);
	spinlock_unlock(&sensor_lock);
	sensor_core_put(core);
}

void sensor_scale_changed(struct sensor_device*sensor,unsigned int channel,struct sensor_scale scale){
	sensor_core*core;
	bool notify=false;

	if(!sensor||!scale.num||!scale.den)return;
	spinlock_lock(&sensor_lock);
	core=sensor->core;
	if(core&&core->registered&&!core->unregistering&&channel<sensor->nchannels){
		core->scales[channel]=scale;
		core->generation++;
		__atomic_fetch_add(&core->calls,1,__ATOMIC_ACQ_REL);
		notify=true;
	}
	spinlock_unlock(&sensor_lock);
	if(notify){
		sensor_ipcbus_scale_changed(sensor);
		__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
	}
}

uint64_t sensor_device_generation(struct sensor_device*sensor){
	sensor_core*core;
	uint64_t generation=0;
	if(!sensor)return 0;
	spinlock_lock(&sensor_lock);
	core=sensor->core;
	if(core&&core->registered&&!core->unregistering)generation=core->generation;
	spinlock_unlock(&sensor_lock);
	return generation;
}

int sensor_device_snapshot_scales(struct sensor_device*sensor,
	struct sensor_scale*scales,unsigned int count,uint64_t*generation){
	sensor_core*core;
	int r=0;
	if(!sensor||!scales||!generation||count!=sensor->nchannels)return EINVAL;
	spinlock_lock(&sensor_lock);
	core=sensor->core;
	if(!core||!core->registered||core->unregistering)r=ENODEV;
	else{
		memcpy(scales,core->scales,count*sizeof(*scales));
		*generation=core->generation;
	}
	spinlock_unlock(&sensor_lock);
	return r;
}

/*
 * A thermal bridge wraps a provider's own channels for thermal-sensors, so
 * when both claim a channel a thermal lookup takes the bridge and an io lookup
 * the provider itself; two claimants of the same kind stay ambiguous.
 */
static sensor_core*sensor_find(
	struct device*provider,const of_phandle_args*args,bool thermal,
	struct sensor_device**sensor_out,unsigned int*index_out
){
	typedef struct sensor_candidate{
		struct sensor_device*sensor;
		sensor_core*core;
	}sensor_candidate;
	sensor_candidate*candidates;
	sensor_core*core,*chosen=NULL;
	struct sensor_device*sensor;
	struct sensor_device*chosen_sensor=NULL;
	unsigned int chosen_index=0;
	size_t capacity,count;
	int error=0,rejected=0;

	if(!args||!sensor_out||!index_out)
		EPRET(EINVAL);
	for(;;){
		capacity=0;
		spinlock_lock(&sensor_lock);
		for(sensor=sensor_devices;sensor;sensor=((sensor_core*)sensor->core)->next)
			if(provider?sensor->dev==provider:
				sensor->dev&&of_node_equal(&sensor->dev->of,(of_node*)&args->node))
				capacity++;
		spinlock_unlock(&sensor_lock);
		if(!capacity)EPRET(EPROBE_DEFER);
		if(capacity>SIZE_MAX/sizeof(*candidates))EPRET(EOVERFLOW);
		if(!(candidates=zalloc(capacity*sizeof(*candidates))))EPRET(ENOMEM);
		count=0;
		spinlock_lock(&sensor_lock);
		for(sensor=sensor_devices;sensor;sensor=((sensor_core*)sensor->core)->next){
			core=sensor->core;
			if(!core->registered||core->unregistering||
				(provider?sensor->dev!=provider:
				 !sensor->dev||!of_node_equal(&sensor->dev->of,
					(of_node*)&args->node)))
				continue;
			if(count==capacity)break;
			__atomic_fetch_add(&core->calls,1,__ATOMIC_ACQ_REL);
			candidates[count++]=(sensor_candidate){sensor,sensor_core_get(core)};
		}
		spinlock_unlock(&sensor_lock);
		if(!sensor)break;
		for(size_t i=0;i<count;i++){
			__atomic_fetch_sub(&candidates[i].core->calls,1,__ATOMIC_ACQ_REL);
			sensor_core_put(candidates[i].core);
		}
		free(candidates);
	}
	if(!count){free(candidates);EPRET(EPROBE_DEFER);}
	for(size_t i=0;i<count;i++){
		unsigned int index=0;
		int r=0;
		sensor=candidates[i].sensor;
		if(sensor->ops->of_xlate){
			mutex_lock_uninterruptible(&candidates[i].core->ops_lock);
			r=sensor->ops->of_xlate(sensor,args,&index);
			mutex_unlock(&candidates[i].core->ops_lock);
		}
		else if(args->args_count)index=args->args[0];
		if(!r&&(index>INT_MAX||index>=sensor->nchannels))r=ERANGE;
		if(!r){
			if(chosen){
				if(chosen_sensor->thermal_bridge==sensor->thermal_bridge){error=EEXIST;break;}
				if(sensor->thermal_bridge!=thermal)continue;
			}
			chosen=candidates[i].core;
			chosen_sensor=sensor;
			chosen_index=index;
		}else if(r!=EINVAL&&r!=ERANGE&&r!=ENOENT){
			error=r;
			break;
		}else if(!rejected)rejected=r;
	}
	for(size_t i=0;i<count;i++){
		__atomic_fetch_sub(&candidates[i].core->calls,1,__ATOMIC_ACQ_REL);
		if(error||candidates[i].core!=chosen)sensor_core_put(candidates[i].core);
	}
	free(candidates);
	if(!chosen||error){
		if(!error)error=rejected?:EPROBE_DEFER;
		EPRET(error);
	}
	*sensor_out=chosen_sensor;
	*index_out=chosen_index;
	return chosen;
}

static struct sensor_channel*sensor_acquire(
	struct device*consumer,struct device*provider,const of_phandle_args*args
){
	struct sensor_channel*channel;
	struct sensor_device*sensor;
	unsigned int index;
	sensor_core*core;

	core=sensor_find(provider,args,!consumer,&sensor,&index);
	if(!core)
		return NULL;
	channel=zalloc(sizeof(*channel));
	if(!channel){
		sensor_core_put(core);
		return NULL;
	}
	channel->sensor=sensor;
	channel->core=core;
	channel->consumer=consumer;
	channel->index=index;
	channel->refs=1;
	return channel;
}

static struct sensor_channel*sensor_acquire_args(struct device*consumer,const of_phandle_args*args){
	struct device*provider;
	of_node node;

	if(!args)
		EPRET(EINVAL);
	node=args->node;
	provider=device_find_by_node(of_node_get_fdt(&node),node.node);
	return sensor_acquire(consumer,provider,args);
}

struct sensor_channel*sensor_channel_get_index(struct device*consumer,unsigned int index){
	of_phandle_args args;
	int error;

	if(!consumer||index>INT_MAX)
		EPRET(EINVAL);
	error=of_parse_phandle_with_args(&consumer->of,"io-channels","#io-channel-cells",(int)index,&args);
	if(error)
		EPRET(error);
	return sensor_acquire_args(consumer,&args);
}

struct sensor_channel*sensor_channel_get_args(struct device*consumer,const of_phandle_args*args){
	if(!args)
		EPRET(EINVAL);
	return sensor_acquire_args(consumer,args);
}

struct sensor_channel*sensor_channel_get_of(const of_phandle_args*args){
	return sensor_channel_get_args(NULL,args);
}

struct sensor_channel*sensor_channel_get_of_registered(const of_phandle_args*args){
	struct device*provider;
	of_node node;
	int error;

	if(!args)EPRET(EINVAL);
	node=args->node;
	provider=device_find_by_node(of_node_get_fdt(&node),node.node);
	if(!provider){
		error=errno;
		EPRET(error==ENOENT||error==EAGAIN?EPROBE_DEFER:error?error:EPROBE_DEFER);
	}
	return sensor_acquire(NULL,provider,args);
}

struct sensor_channel*sensor_channel_get_device(struct sensor_device*sensor,
	unsigned int index){
	sensor_core*core;
	struct sensor_channel*channel;
	if(!sensor||index>=sensor->nchannels)
		EPRET(EINVAL);
	spinlock_lock(&sensor_lock);
	core=sensor->core;
	if(!core||!core->registered||core->unregistering){
		spinlock_unlock(&sensor_lock);
		EPRET(ENODEV);
	}
	sensor_core_get(core);
	spinlock_unlock(&sensor_lock);
	channel=zalloc(sizeof(*channel));
	if(!channel){
		sensor_core_put(core);
		EPRET(ENOMEM);
	}
	channel->sensor=sensor;
	channel->core=core;
	channel->index=index;
	channel->refs=1;
	return channel;
}

struct sensor_channel*sensor_channel_get_prop(struct device*consumer,const char*property,unsigned int channel){
	of_phandle_args args;
	int error;

	if(!consumer||!property||!*property)
		EPRET(EINVAL);
	error=of_parse_phandle_with_fixed_args(&consumer->of,property,0,0,&args);
	if(error)
		EPRET(error);
	if(args.args_count>=OF_MAX_PHANDLE_ARGS)
		EPRET(EOVERFLOW);
	args.args[args.args_count++]=channel;
	return sensor_acquire_args(consumer,&args);
}

struct sensor_device*sensor_channel_device(struct sensor_channel*channel){
	return channel?channel->sensor:NULL;
}

struct sensor_channel*sensor_channel_get(struct device*consumer,const char*name){
	fdt tree;
	int index;

	if(!consumer||!name||!*name)
		EPRET(EINVAL);
	tree=of_node_get_fdt(&consumer->of);
	if(!tree)
		EPRET(ENODEV);
	index=fdt_stringlist_search(tree,consumer->of.node,"io-channel-names",name);
	if(index<0)
		EPRET(ENOENT);
	return sensor_channel_get_index(consumer,(unsigned int)index);
}

void sensor_channel_put(struct sensor_channel*channel){
	if(!channel)
		return;
	sensor_core_put(channel->core);
	free(channel);
}

static int64_t sensor_scale_sum(int64_t value, int64_t offset, int64_t num,
				uint32_t den)
{
	/* Keep the full product in limbs until division fixes its final range. */
	uint64_t lhs = value < 0 ? (uint64_t)-(value + 1) + 1 : (uint64_t)value;
	uint64_t rhs = offset < 0 ? (uint64_t)-(offset + 1) + 1 : (uint64_t)offset;
	uint64_t factor = num < 0 ? (uint64_t)-(num + 1) + 1 : (uint64_t)num;
	uint32_t sum[3] = {0, 0, 0}, multiplier[2], product[5] = {0};
	uint64_t carry, remainder = 0, part, magnitude;
	bool negative = value < 0;

	if (!den)
		return negative ? INT64_MIN : INT64_MAX;

	if ((value < 0) == (offset < 0)) {
		carry = (uint64_t)(uint32_t)lhs + (uint32_t)rhs;
		sum[0] = (uint32_t)carry;
		carry = (lhs >> 32) + (rhs >> 32) + (carry >> 32);
		sum[1] = (uint32_t)carry;
		sum[2] = (uint32_t)(carry >> 32);
	} else if (lhs >= rhs) {
		uint64_t difference = lhs - rhs;
		sum[0] = (uint32_t)difference;
		sum[1] = (uint32_t)(difference >> 32);
	} else {
		uint64_t difference = rhs - lhs;
		sum[0] = (uint32_t)difference;
		sum[1] = (uint32_t)(difference >> 32);
		negative = offset < 0;
	}
	negative = negative != (num < 0);
	multiplier[0] = (uint32_t)factor;
	multiplier[1] = (uint32_t)(factor >> 32);
	for (size_t i = 0; i < ARRAYLEN(sum); i++) {
		carry = 0;
		for (size_t j = 0; j < ARRAYLEN(multiplier); j++) {
			part = (uint64_t)sum[i] * multiplier[j] + product[i+j] + carry;
			product[i+j] = (uint32_t)part;
			carry = part >> 32;
		}
		for (size_t j = i + ARRAYLEN(multiplier); carry &&
			j < ARRAYLEN(product); j++) {
			part = (uint64_t)product[j] + carry;
			product[j] = (uint32_t)part;
			carry = part >> 32;
		}
	}
	for (size_t i = ARRAYLEN(product); i-- > 0;) {
		part = (remainder << 32) | product[i];
		product[i] = (uint32_t)(part / den);
		remainder = part % den;
	}
	if (product[4] || product[3] || product[2] ||
		product[1] > (negative ? 0x80000000U : 0x7fffffffU) ||
		(product[1] == 0x80000000U && (!negative || product[0])))
		return negative ? INT64_MIN : INT64_MAX;
	magnitude = ((uint64_t)product[1] << 32) | product[0];
	if (negative)
		return magnitude == (uint64_t)INT64_MAX + 1 ?
			INT64_MIN : -(int64_t)magnitude;
	return (int64_t)magnitude;
}

int sensor_channel_get_info(struct sensor_channel*channel,enum sensor_type*type,uint32_t*flags){
	sensor_core*core;
	const struct sensor_channel_spec*spec;
	int r=0;

	if(!channel||!channel->sensor||!type||!flags)
		return EINVAL;
	core=channel->core;
	spinlock_lock(&sensor_lock);
	if(!core->registered||core->unregistering){
		spinlock_unlock(&sensor_lock);
		return ENODEV;
	}
	__atomic_fetch_add(&core->calls,1,__ATOMIC_ACQ_REL);
	spinlock_unlock(&sensor_lock);
	if(channel->index>=channel->sensor->nchannels)
		r=EINVAL;
	else{
		spec=&channel->sensor->channels[channel->index];
		*type=spec->type;
		*flags=spec->flags;
	}
	__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
	return r;
}

int sensor_channel_get_scale(struct sensor_channel*channel,
	struct sensor_scale*scale,int64_t*offset){
	sensor_core*core;
	const struct sensor_channel_spec*spec;
	int r=0;

	if(!channel||!channel->sensor||!scale||!offset)
		return EINVAL;
	core=channel->core;
	spinlock_lock(&sensor_lock);
	if(!core->registered||core->unregistering){
		spinlock_unlock(&sensor_lock);
		return ENODEV;
	}
	__atomic_fetch_add(&core->calls,1,__ATOMIC_ACQ_REL);
	spinlock_unlock(&sensor_lock);
	if(channel->index>=channel->sensor->nchannels)
		r=EINVAL;
	else{
		spec=&channel->sensor->channels[channel->index];
		spinlock_lock(&sensor_lock);
		*scale=core->scales[channel->index];
		spinlock_unlock(&sensor_lock);
		*offset=spec->offset;
	}
	__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
	return r;
}

static int sensor_read_internal(struct sensor_channel*channel,int64_t*raw,int64_t*micro){
	sensor_core*core;
	const struct sensor_channel_spec*spec;
	struct sensor_scale scale;
	int64_t value=0;
	int r;

	if(!channel||!channel->sensor||!raw||!micro)
		return EINVAL;
	core=channel->core;
	spinlock_lock(&sensor_lock);
	if(!core->registered||core->unregistering){
		spinlock_unlock(&sensor_lock);
		return ENODEV;
	}
	if(channel->index>=channel->sensor->nchannels){
		spinlock_unlock(&sensor_lock);
		return EINVAL;
	}
	__atomic_fetch_add(&core->calls,1,__ATOMIC_ACQ_REL);
	spinlock_unlock(&sensor_lock);
	spec=&channel->sensor->channels[channel->index];
	mutex_lock_uninterruptible(&core->ops_lock);
	r=channel->sensor->ops->read(channel->sensor,channel->index,&value);
	mutex_unlock(&core->ops_lock);
	if(r)
		goto done;
	if (spec->flags & SENSOR_CH_PROCESSED) {
		spinlock_lock(&sensor_lock);
		scale=core->scales[channel->index];
		spinlock_unlock(&sensor_lock);
		int64_t rounded = sensor_scale_sum(
			value, spec->offset, scale.num, scale.den);
		*raw = value;
		*micro = rounded;
	} else {
		*raw=value;
		*micro=value;
	}
	r=0;
done:
	__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
	return r;
}

int sensor_channel_read(struct sensor_channel*channel,int64_t*micro){
	int64_t raw;

	return sensor_read_internal(channel,&raw,micro);
}

int sensor_channel_read_sample(struct sensor_channel*channel,int64_t*raw,int64_t*micro){
	return sensor_read_internal(channel,raw,micro);
}

int sensor_channel_read_raw(struct sensor_channel*channel,int64_t*raw){
	int64_t micro;

	return sensor_read_internal(channel,raw,&micro);
}

int sensor_channel_write(struct sensor_channel*channel,int64_t value){
	sensor_core*core;
	const struct sensor_channel_spec*spec;
	int r;

	if(!channel||!channel->sensor)
		return EINVAL;
	core=channel->core;
	spinlock_lock(&sensor_lock);
	if(!core->registered||core->unregistering){
		spinlock_unlock(&sensor_lock);
		return ENODEV;
	}
	__atomic_fetch_add(&core->calls,1,__ATOMIC_ACQ_REL);
	spinlock_unlock(&sensor_lock);
	if(channel->index>=channel->sensor->nchannels){
		__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
		return EINVAL;
	}
	spec=&channel->sensor->channels[channel->index];
	if(!(spec->flags&SENSOR_CH_OUTPUT)){
		__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
		return EINVAL;
	}
	if(!channel->sensor->ops->write){
		__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
		return EINVAL;
	}
	mutex_lock_uninterruptible(&core->ops_lock);
	r=channel->sensor->ops->write(channel->sensor,channel->index,value);
	mutex_unlock(&core->ops_lock);
	__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
	return r;
}

int sensor_channel_set_thresholds(struct sensor_channel*channel,
	int64_t low,int64_t high,int64_t hysteresis){
	sensor_core*core;
	const struct sensor_channel_spec*spec;
	int r;

	if(!channel||!channel->sensor)
		return EINVAL;
	core=channel->core;
	spinlock_lock(&sensor_lock);
	if(!core->registered||core->unregistering){
		spinlock_unlock(&sensor_lock);
		return ENODEV;
	}
	if(channel->index>=channel->sensor->nchannels){
		spinlock_unlock(&sensor_lock);
		return EINVAL;
	}
	__atomic_fetch_add(&core->calls,1,__ATOMIC_ACQ_REL);
	spinlock_unlock(&sensor_lock);
	spec=&channel->sensor->channels[channel->index];
	if(!(spec->flags&SENSOR_CH_THRESHOLD)||!channel->sensor->ops->set_thresholds)
		r=ENOTSUP;
	else{
		mutex_lock_uninterruptible(&core->ops_lock);
		r=channel->sensor->ops->set_thresholds(channel->sensor,channel->index,
		low,high,hysteresis);
		mutex_unlock(&core->ops_lock);
	}
	__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
	return r;
}

static bool sensor_watch_above(const struct sensor_watch_config*config,int64_t value,
	bool previous){
	int64_t high=config->high,low=config->low;
	if(previous){
		if(low>INT64_MAX-config->hysteresis)low=INT64_MAX;
		else low+=config->hysteresis;
		return value>low;
	}
	return value>=high;
}

static void sensor_watch_emit(struct sensor_watch*watch,enum sensor_event_kind kind,
	int64_t value,bool rising){
	struct sensor_event event={
		.kind=kind,.value=value,.timestamp_ns=system_sample_ns(),.rising=rising,
	};
	if(watch->callback)watch->callback(watch,&event,watch->private);
}

static void sensor_watch_put(struct sensor_watch*watch);

static int sensor_watch_worker(void*data){
	struct sensor_watch*watch=data;
	uint64_t period;
	int64_t value;
	int r;
	for(;;){
		spinlock_lock(&watch->lock);
		if(watch->cancelled){
			spinlock_unlock(&watch->lock);
			break;
		}
		period=watch->config.period_ns;
		spinlock_unlock(&watch->lock);
		if(!period)period=100000000;
		(void)wait_for_completion_timeout(&watch->changed,
			MIN(period/1000000U?:1U,UINT_MAX));
		spinlock_lock(&watch->lock);
		if(watch->cancelled){
			spinlock_unlock(&watch->lock);
			break;
		}
		spinlock_unlock(&watch->lock);
		r=sensor_channel_read(watch->channel,&value);
		if(r==ENODEV){
			sensor_watch_emit(watch,SENSOR_EVENT_GONE,0,false);
			break;
		}
		if(r){
			sensor_watch_emit(watch,SENSOR_EVENT_ERROR,r,false);
			continue;
		}
		spinlock_lock(&watch->lock);
		if(watch->config.kind==SENSOR_WATCH_PERIODIC){
			spinlock_unlock(&watch->lock);
			sensor_watch_emit(watch,SENSOR_EVENT_SAMPLE,value,false);
			continue;
		}
		if(!watch->have_value){
			watch->above=sensor_watch_above(&watch->config,value,false);
			watch->have_value=true;
		}else{
			bool above=sensor_watch_above(&watch->config,value,watch->above);
			if(above!=watch->above){
				watch->above=above;
				spinlock_unlock(&watch->lock);
				sensor_watch_emit(watch,SENSOR_EVENT_THRESHOLD,value,above);
				continue;
			}
		}
		spinlock_unlock(&watch->lock);
	}
	spinlock_lock(&watch->lock);
	watch->completed = true;
	spinlock_unlock(&watch->lock);
#ifdef CONFIG_SELFTEST
	void (*complete_hook)(void) =
		__atomic_load_n(&sensor_watch_complete_test_hook, __ATOMIC_ACQUIRE);
	if (complete_hook)
		complete_hook();
#endif
	sensor_watch_put(watch);
	return 0;
}

static void sensor_watch_put(struct sensor_watch*watch){
	bool free_now=false;
	spinlock_lock(&watch->lock);
	if(--watch->refs==0)free_now=true;
	spinlock_unlock(&watch->lock);
	if(free_now){
		sensor_channel_put(watch->channel);
		free(watch);
	}
}

static void sensor_watch_unlink(struct sensor_watch*watch){
	struct sensor_watch**at;
	sensor_core*core=watch->channel->core;
	spinlock_lock(&sensor_lock);
	for(at=&core->watches;*at&&*at!=watch;at=&(*at)->next);
	if(*at)*at=watch->next;
	spinlock_unlock(&sensor_lock);
}

static int sensor_watch_program(struct sensor_channel*channel,
	struct sensor_watch*changed,const struct sensor_watch_config*replacement){
	sensor_core*core=channel->core;
	int64_t low=INT64_MIN,high=INT64_MAX,hysteresis=INT64_MAX;
	bool found=false;
	spinlock_lock(&sensor_lock);
	for(struct sensor_watch*watch=core->watches;watch;watch=watch->next){
		struct sensor_watch_config config;
		bool cancelled;
		if(watch->channel->index!=channel->index)continue;
		spinlock_lock(&watch->lock);
		cancelled=watch->cancelled;
		config=watch==changed&&replacement?*replacement:watch->config;
		spinlock_unlock(&watch->lock);
		if(cancelled||config.kind!=SENSOR_WATCH_THRESHOLD)continue;
		low=MAX(low,config.low);
		high=MIN(high,config.high);
		hysteresis=MIN(hysteresis,config.hysteresis);
		found=true;
	}
	spinlock_unlock(&sensor_lock);
	if(low>high)return 0;
	int r=sensor_channel_set_thresholds(channel,low,high,found?hysteresis:0);
	return r==ENOTSUP?0:r;
}

int sensor_channel_watch(struct sensor_channel*channel,
	const struct sensor_watch_config*config,sensor_watch_callback callback,
	void*private,struct sensor_watch**out){
	struct sensor_watch*watch;
	struct sensor_channel*held;
	int r;
	if(!channel||!config||!callback||!out||config->kind>SENSOR_WATCH_THRESHOLD)
		return EINVAL;
	*out=NULL;
	if(config->kind==SENSOR_WATCH_THRESHOLD&&
		(config->low>config->high||config->hysteresis<0))return EINVAL;
	watch=zalloc(sizeof(*watch));
	if(!watch)return ENOMEM;
	held=zalloc(sizeof(*held));
	if(!held){
		free(watch);
		return ENOMEM;
	}
	*held=*channel;
	held->core=sensor_core_get(channel->core);
	held->refs=1;
	watch->channel=held;
	watch->config=*config;
	watch->callback=callback;
	watch->private=private;
	watch->refs=1;
	spinlock_init(&watch->lock);
	mutex_init(&watch->update_lock,"sensor-watch-update");
	completion_init(&watch->changed,"sensor-watch");
	mutex_lock_uninterruptible(&held->core->watch_lock);
	spinlock_lock(&sensor_lock);
	if(!held->core->registered||held->core->unregistering){
		spinlock_unlock(&sensor_lock);
		mutex_unlock(&held->core->watch_lock);
		sensor_channel_put(held);
		free(watch);
		return ENODEV;
	}
	watch->next=held->core->watches;
	held->core->watches=watch;
	spinlock_unlock(&sensor_lock);
	if(config->kind==SENSOR_WATCH_THRESHOLD&&
		(r=sensor_watch_program(held,NULL,NULL))!=0){
		sensor_watch_unlink(watch);
		mutex_unlock(&held->core->watch_lock);
		sensor_watch_put(watch);
		return r;
	}
	watch->task=task_create_kernel_ex("sensor-watch",sensor_watch_worker,watch,
		TASK_PRIORITY_DEFAULT,false);
	if(!watch->task){
		sensor_watch_unlink(watch);
		(void)sensor_watch_program(held,NULL,NULL);
		mutex_unlock(&held->core->watch_lock);
		sensor_watch_put(watch);
		return errno?:ENOMEM;
	}
	spinlock_lock(&watch->lock);
	watch->refs++;
	watch->completed = false;
	watch->started = true;
	spinlock_unlock(&watch->lock);
	if((r=task_start(watch->task))!=0){
		spinlock_lock(&watch->lock);
		watch->started=false;
		watch->completed=true;
		spinlock_unlock(&watch->lock);
		task_free(watch->task);
		sensor_watch_unlink(watch);
		(void)sensor_watch_program(held,NULL,NULL);
		mutex_unlock(&held->core->watch_lock);
		sensor_watch_put(watch);
		sensor_watch_put(watch);
		return r;
	}
	mutex_unlock(&held->core->watch_lock);
#ifdef CONFIG_SELFTEST
	void (*hook)(struct sensor_watch *) =
		__atomic_load_n(&sensor_watch_start_test_hook, __ATOMIC_ACQUIRE);
	if (hook && held->sensor == __atomic_load_n(&sensor_watch_start_test_target,
						    __ATOMIC_RELAXED))
		hook(watch);
#endif
	spinlock_lock(&watch->lock);
	bool cancelled=watch->cancelled;
	if(!cancelled){
		watch->published=true;
		*out=watch;
	}
	spinlock_unlock(&watch->lock);
	if(cancelled){
		sensor_watch_put(watch);
		return ECANCELED;
	}
	return 0;
}

int sensor_watch_update(struct sensor_watch*watch,
	const struct sensor_watch_config*config){
	int r=0;
	bool program;
	if(!watch||!config||config->kind>SENSOR_WATCH_THRESHOLD||
		(config->kind==SENSOR_WATCH_THRESHOLD&&
		(config->low>config->high||config->hysteresis<0)))return EINVAL;
	spinlock_lock(&watch->lock);
	if(watch->cancelled){
		spinlock_unlock(&watch->lock);
		return ENODEV;
	}
	watch->updates++;
	spinlock_unlock(&watch->lock);
	mutex_lock_uninterruptible(&watch->update_lock);
	spinlock_lock(&watch->lock);
	if(watch->cancelled)r=ENODEV;
	program=watch->config.kind==SENSOR_WATCH_THRESHOLD||
		config->kind==SENSOR_WATCH_THRESHOLD;
	spinlock_unlock(&watch->lock);
	if(r)goto done;
	mutex_lock_uninterruptible(&watch->channel->core->watch_lock);
	if(program)r=sensor_watch_program(watch->channel,watch,config);
	if(r){
		mutex_unlock(&watch->channel->core->watch_lock);
		goto done;
	}
	spinlock_lock(&watch->lock);
	if(watch->cancelled){
		spinlock_unlock(&watch->lock);
		mutex_unlock(&watch->channel->core->watch_lock);
		r=ENODEV;
		goto done;
	}
	watch->config=*config;
	watch->have_value=false;
	spinlock_unlock(&watch->lock);
	mutex_unlock(&watch->channel->core->watch_lock);
	complete(&watch->changed);
done:
	mutex_unlock(&watch->update_lock);
	spinlock_lock(&watch->lock);
	watch->updates--;
	spinlock_unlock(&watch->lock);
	return r;
}

void sensor_watch_cancel(struct sensor_watch*watch){
	bool program,drop_caller=false;
	if(!watch)return;
	spinlock_lock(&watch->lock);
	if(watch->cancelled){
		if(watch->published&&!watch->caller_released){
			watch->caller_released=true;
			drop_caller=true;
		}
		spinlock_unlock(&watch->lock);
		if(drop_caller)sensor_watch_put(watch);
		return;
	}
	watch->cancelled=true;
	program=watch->config.kind==SENSOR_WATCH_THRESHOLD;
	spinlock_unlock(&watch->lock);
	for(;;){
		spinlock_lock(&watch->lock);
		bool idle=!watch->updates;
		spinlock_unlock(&watch->lock);
		if(idle)break;
		task_msleep(1);
	}
	mutex_lock_uninterruptible(&watch->channel->core->watch_lock);
	sensor_watch_unlink(watch);
	if(program)(void)sensor_watch_program(watch->channel,NULL,NULL);
	mutex_unlock(&watch->channel->core->watch_lock);
	complete(&watch->changed);
	if(watch->started){
		if (watch->task == task_current()) {
			(void)task_detach(watch->task);
			return;
		}
		while(task_join(watch->task,NULL))task_yield();
	}
	spinlock_lock(&watch->lock);
	if(watch->published&&!watch->caller_released){
		watch->caller_released=true;
		drop_caller=true;
	}
	spinlock_unlock(&watch->lock);
	if(drop_caller)sensor_watch_put(watch);
}

int sensor_watch_alive(struct sensor_watch *watch)
{
	bool alive;
	if (!watch)
		return EINVAL;
	spinlock_lock(&watch->lock);
	alive = !watch->cancelled && !watch->completed;
	spinlock_unlock(&watch->lock);
	return alive ? 0 : ENODEV;
}

int sensor_channel_read_scaled(struct sensor_channel*channel,int exp10,int*value){
	int64_t micro;
	int shift;
	int64_t wide;
	int r;

	if(!channel||!value)
		return EINVAL;
	if(exp10>3||exp10<-27)
		return ERANGE;
	r=sensor_channel_read(channel,&micro);
	if(r)
		return r;
	shift=-exp10-6;
	if(shift>0){
		wide=micro;
		while(shift--){
			if(__builtin_mul_overflow(wide,10,&wide))
				return ERANGE;
		}
	}else{
		wide=micro;
		while(shift++)
			wide/=10;
	}
	if(wide<INT_MIN||wide>INT_MAX)
		return ERANGE;
	*value=(int)wide;
	return 0;
}
