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
	core=zalloc(sizeof(*core));
	if(!core)
		return ENOMEM;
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
	sensor->core=NULL;
	sensor_core_put(core);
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
		EPRET(error==EAGAIN?EPROBE_DEFER:error?error:EPROBE_DEFER);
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

static uint64_t sensor_magnitude(int64_t value){
	return value<0?0-(uint64_t)value:(uint64_t)value;
}

static int64_t sensor_convert(int64_t value,const struct sensor_channel_spec*spec){
	uint64_t left=sensor_magnitude(value),right=sensor_magnitude(spec->offset),sum;
	bool negative=value<0,carry=false;
	if(negative==(spec->offset<0))carry=__builtin_add_overflow(left,right,&sum);
	else if(left<right){
		sum=right-left;
		negative=!negative;
	}else sum=left-right;
	negative^=spec->scale.num<0;
	uint64_t numerator=sensor_magnitude(spec->scale.num),denominator=spec->scale.den;
	uint64_t limit=negative?(1ULL<<63):INT64_MAX,whole,remainder;
	int64_t saturated=negative?INT64_MIN:INT64_MAX;
	if(carry){
		/* Only INT64_MIN + INT64_MIN has magnitude 2^64. */
		if(denominator==1)return saturated;
		whole=UINT64_MAX/denominator;
		remainder=UINT64_MAX%denominator+1;
		if(remainder==denominator){whole++;remainder=0;}
	}else{
		whole=sum/denominator;
		remainder=sum%denominator;
	}
	if(whole>limit/numerator)return saturated;
	uint64_t result,fraction,product;
	if(__builtin_mul_overflow(whole,numerator,&result))return saturated;
	/* r < d <= UINT32_MAX; the fraction is floor(r*n/d) < n <= 2^63. */
	if(__builtin_mul_overflow(remainder,numerator/denominator,&fraction)||
		__builtin_mul_overflow(remainder,numerator%denominator,&product)||
		__builtin_add_overflow(fraction,product/denominator,&fraction))return saturated;
	if(fraction>limit-result)return saturated;
	result+=fraction;
	if(!negative)return (int64_t)result;
	return result==(1ULL<<63)?INT64_MIN:-(int64_t)result;
}

static int sensor_read_internal(struct sensor_channel*channel,int64_t*raw,int64_t*micro){
	sensor_core*core;
	const struct sensor_channel_spec*spec;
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
	__atomic_fetch_add(&core->calls,1,__ATOMIC_ACQ_REL);
	spinlock_unlock(&sensor_lock);
	if(channel->index>=channel->sensor->nchannels){
		__atomic_fetch_sub(&core->calls,1,__ATOMIC_ACQ_REL);
		return EINVAL;
	}
	spec=&channel->sensor->channels[channel->index];
	r=channel->sensor->ops->read(channel->sensor,channel->index,&value);
	if(r)
		goto done;
	if(spec->flags&SENSOR_CH_PROCESSED){
		*raw=value;
		*micro=sensor_convert(value,spec);
	}else{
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
