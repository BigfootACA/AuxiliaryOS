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
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/sensors/sensor.h>

struct sensor_channel{
	struct sensor_device*sensor;
	struct sensor_core*core;
	struct device*consumer;
	unsigned int index;
	unsigned int refs;
};

typedef struct sensor_core{
	struct sensor_device*next;
	bool registered;
	bool unregistering;
	unsigned int users;
	unsigned int calls;
	struct sensor_scale scales[];
}sensor_core;

static spinlock sensor_lock=spinlock_initiator;
static struct sensor_device*sensor_devices;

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
	spinlock_lock(&sensor_lock);
	for(it=sensor_devices;it;it=((sensor_core*)it->core)->next)
		if(it==sensor||it->dev==sensor->dev||!strcmp(it->name,sensor->name))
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
	return 0;
}

void sensor_device_unregister(struct sensor_device*sensor){
	sensor_core*core;
	struct sensor_device**at;

	if(!sensor||!sensor->core)
		return;
	core=sensor->core;
	spinlock_lock(&sensor_lock);
	for(at=&sensor_devices;*at&&*at!=sensor;at=&((sensor_core*)(*at)->core)->next)
		;
	if(*at)
		*at=core->next;
	core->registered=false;
	core->unregistering=true;
	spinlock_unlock(&sensor_lock);
	while(__atomic_load_n(&core->calls,__ATOMIC_ACQUIRE))
		task_msleep(1);
	spinlock_lock(&sensor_lock);
	sensor->core=NULL;
	spinlock_unlock(&sensor_lock);
	sensor_core_put(core);
}

void sensor_scale_changed(struct sensor_device*sensor,unsigned int channel,struct sensor_scale scale){
	sensor_core*core;

	if(!sensor||!scale.num||!scale.den)return;
	spinlock_lock(&sensor_lock);
	core=sensor->core;
	if(core&&core->registered&&!core->unregistering&&channel<sensor->nchannels)
		core->scales[channel]=scale;
	spinlock_unlock(&sensor_lock);
}

static sensor_core*sensor_find(
	struct device*provider,const of_phandle_args*args,
	struct sensor_device**sensor_out,unsigned int*index_out
){
	sensor_core*core=NULL;
	struct sensor_device*sensor;
	unsigned int index=0;

	if(!provider||!args||!sensor_out||!index_out)
		EPRET(EINVAL);
	spinlock_lock(&sensor_lock);
	for(sensor=sensor_devices;sensor;sensor=((sensor_core*)sensor->core)->next){
		core=sensor->core;
		if(core->registered&&!core->unregistering&&sensor->dev==provider){
			__atomic_fetch_add(&core->calls,1,__ATOMIC_ACQ_REL);
			sensor_core_get(core);
			break;
		}
		core=NULL;
	}
	spinlock_unlock(&sensor_lock);
	if(!core)
		EPRET(EPROBE_DEFER);
	if(args->args_count){
		int r=0;
		unsigned int candidate;

		if(sensor->ops->of_xlate)
			r=sensor->ops->of_xlate(sensor,args,&index);
		else
			index=args->args[0];
		if(r){
			__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
			sensor_core_put(core);
			EPRET(r);
		}
		candidate=index;
		if(candidate>INT_MAX||candidate>=sensor->nchannels){
			__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
			sensor_core_put(core);
			EPRET(ERANGE);
		}
	}else{
		if(sensor->ops->of_xlate){
			int r=sensor->ops->of_xlate(sensor,args,&index);

			if(r){
				__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
				sensor_core_put(core);
				EPRET(r);
			}
		}
		if(index>=sensor->nchannels){
			__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
			sensor_core_put(core);
			EPRET(ERANGE);
		}
	}
	__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
	*sensor_out=sensor;
	*index_out=index;
	return core;
}

static struct sensor_channel*sensor_acquire(
	struct device*consumer,struct device*provider,const of_phandle_args*args
){
	struct sensor_channel*channel;
	struct sensor_device*sensor;
	unsigned int index;
	sensor_core*core;

	core=sensor_find(provider,args,&sensor,&index);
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
	int error;

	if(!consumer||!args)
		EPRET(EINVAL);
	node=args->node;
	provider=device_find_by_node(of_node_get_fdt(&node),node.node);
	if(!provider){
		error=errno;
		EPRET(error==ENOENT||error==EAGAIN?EPROBE_DEFER:error?error:EPROBE_DEFER);
	}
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
	if(!consumer||!args)
		EPRET(EINVAL);
	return sensor_acquire_args(consumer,args);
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
	r=channel->sensor->ops->read(channel->sensor,channel->index,&value);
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
	r=channel->sensor->ops->write(channel->sensor,channel->index,value);
	__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
	return r;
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
