// SPDX-License-Identifier: LGPL-3.0-or-later
#include<kernel/tests/selftest.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include"../../drivers/base/bus-private.h"
#include"sensor-sim.h"

static fdt sensor_sim_dt_slots[8];
static void*sensor_sim_dt_storage[8];
static bool sensor_sim_dt_used[8];
/* Keep fixture blobs alive for deferred readers after the test releases its
 * fixture; the small test process intentionally retains the storage. */

static int sensor_sim_read(struct sensor_device*sensor,unsigned int channel,int64_t*value){
	struct sensor_sim*sim=sensor->private;

	if(!sim||!value||channel>=sim->sensor.nchannels)
		return EINVAL;
	if(sim->block_read&&sim->block_entered&&sim->block_release){
		complete(sim->block_entered);
		if(selftest_wait_completion(sim->block_release))return EINTR;
	}
	sim->reads++;
	if(sim->error)
		return sim->error;
	*value=sim->raw[channel];
	return 0;
}

static int sensor_sim_configure(struct sensor_device*sensor,uint64_t period_ns){
	struct sensor_sim*sim=sensor->private;

	if(!sim||(period_ns&&period_ns<sim->min_period_ns))
		return EINVAL;
	sim->configured=true;
	return 0;
}

static int sensor_sim_write(struct sensor_device*sensor,unsigned int channel,int64_t value){
	struct sensor_sim*sim=sensor->private;

	if(!sim||channel>=sim->sensor.nchannels)
		return EINVAL;
	if(sim->block_write&&sim->block_entered&&sim->block_release){
		complete(sim->block_entered);
		if(selftest_wait_completion(sim->block_release))return EINTR;
	}
	if(sim->write_error)
		return sim->write_error;
	sim->raw[channel]=value;
	return 0;
}

static int sensor_sim_set_thresholds(
	struct sensor_device*sensor,unsigned int channel,
	int64_t low,int64_t high,int64_t hysteresis
){
	struct sensor_sim*sim=sensor->private;

	if(!sim||channel>=sim->sensor.nchannels)return EINVAL;
	if(sim->block_threshold&&sim->block_entered&&sim->block_release){
		complete(sim->block_entered);
		if(selftest_wait_completion(sim->block_release))return EINTR;
	}
	sim->threshold_calls++;
	sim->threshold_low=low;
	sim->threshold_high=high;
	sim->threshold_hysteresis=hysteresis;
	return sim->threshold_error;
}

static int sensor_sim_of_xlate(struct sensor_device*sensor,const of_phandle_args*args,unsigned int*channel){
	struct sensor_sim*sim=sensor->private;

	if(!sim||!args||!channel)
		return EINVAL;
	if(sim->block_xlate&&sim->block_entered&&sim->block_release){
		complete(sim->block_entered);
		if(selftest_wait_completion(sim->block_release))return EINTR;
	}
	if(sim->of_xlate_error)
		return sim->of_xlate_error;
	if(!args->args_count){
		*channel=0;
		return 0;
	}
	*channel=args->args[0];
	return 0;
}

static const struct sensor_ops sensor_sim_ops={
	.read=sensor_sim_read,
	.write=sensor_sim_write,
	.set_thresholds=sensor_sim_set_thresholds,
	.of_xlate=sensor_sim_of_xlate,
	.configure=sensor_sim_configure,
};

static const driver sensor_sim_driver={
	.id="sensor-sim",
	.name="Sensor simulation fixture",
	.type=DRIVER_GENERIC,
};

int sensor_sim_init(struct sensor_sim*sim,const struct sensor_channel_spec*channels,unsigned int count){
	if(!sim||!channels||!count||count>4)
		return EINVAL;
	memset(sim,0,sizeof(*sim));
	memcpy(sim->channels,channels,count*sizeof(*channels));
	sim->sensor.name="sensor-sim";
	sim->sensor.ops=&sensor_sim_ops;
	sim->sensor.channels=sim->channels;
	sim->sensor.nchannels=count;
	sim->sensor.class=SENSOR_CLASS_ENVIRONMENT;
	sim->dev=device_create_by_driver(&sensor_sim_driver);
	if(!sim->dev)
		return ENOMEM;
	memcpy(sim->dev->id,"sensor-sim",sizeof("sensor-sim"));
	sim->sensor.dev=sim->dev;
	sim->sensor.private=sim;
	return 0;
}

int sensor_sim_register(struct sensor_sim*sim){
	return sim?sensor_device_register(&sim->sensor):EINVAL;
}

void sensor_sim_unregister(struct sensor_sim*sim){
	if(sim)
		sensor_device_unregister(&sim->sensor);
}

void sensor_sim_destroy(struct sensor_sim*sim,struct sensor_sim_dt*fixture){
	if(!sim)return;
	sensor_sim_unregister(sim);
	if(sim->dev){
		if(sim->dev->bus_registered)device_unregister(sim->dev);
		device_bus_flush();
		device_mem_free_all(sim->dev);
		free(sim->dev->data);
		free(sim->dev);
		sim->dev=NULL;
	}
	sensor_sim_dt_free(fixture);
}

int sensor_sim_dt_init(struct sensor_sim_dt*fixture,struct sensor_sim*sim,bool zero_cells){
	int provider,consumer,slot;
	fdt32_t channels[8];
	fdt32_t zero_channels[]={
		cpu_to_fdt32(1),cpu_to_fdt32(1),
	};
	const void*channel_data=zero_cells?zero_channels:channels;
	size_t channel_size;

	if(!fixture||!sim)
		return EINVAL;
	if (sim->sensor.nchannels > ARRAY_SIZE(channels) / 2)
		return EINVAL;
	for (unsigned int i = 0; i < sim->sensor.nchannels; i++) {
		channels[i * 2] = cpu_to_fdt32(1);
		channels[i * 2 + 1] = cpu_to_fdt32(i);
	}
	channel_size = zero_cells ? sizeof(zero_channels) :
		sim->sensor.nchannels * 2 * sizeof(channels[0]);
	memset(fixture,0,sizeof(*fixture));
	for(slot=0;slot<ARRAY_SIZE(sensor_sim_dt_slots);slot++)
		if(!sensor_sim_dt_used[slot])
			break;
	if(slot==ARRAY_SIZE(sensor_sim_dt_slots))
		return ENOMEM;
	if(!sensor_sim_dt_storage[slot])
		sensor_sim_dt_storage[slot]=zalloc(4096);
	if(!sensor_sim_dt_storage[slot])
		return ENOMEM;
	sensor_sim_dt_used[slot]=true;
	fixture->tree_slot=&sensor_sim_dt_slots[slot];
	fixture->tree_storage=sensor_sim_dt_storage[slot];
	fixture->tree=fixture->tree_storage;
	*fixture->tree_slot=fixture->tree;
	if(fdt_create_empty_tree(fixture->tree,4096)!=0)
		goto fail;
	provider=fdt_add_subnode(fixture->tree,0,"sensor-provider");
	if(
		provider<0||fdt_setprop_u32(fixture->tree,provider,"phandle",1)||
		fdt_setprop_u32(fixture->tree,provider,"#io-channel-cells",zero_cells?0:1)
	)
		goto fail;
	consumer=fdt_add_subnode(fixture->tree,0,"sensor-consumer");
	if(
		consumer<0||fdt_setprop_string(fixture->tree,consumer,"io-channel-names",zero_cells?"default":"test")||
		fdt_setprop(fixture->tree,consumer,"io-channels",channel_data,channel_size)
	)
		goto fail;
	provider=fdt_path_offset(fixture->tree,"/sensor-provider");
	consumer=fdt_path_offset(fixture->tree,"/sensor-consumer");
	if(provider<0||consumer<0||provider==consumer)
		goto fail;
	fixture->provider=(of_node){
		.fdt=fixture->tree_slot,
		.node=provider
	};
	fixture->consumer=(of_node){
		.fdt=fixture->tree_slot,
		.node=consumer
	};
	if(sim->dev)
		if(device_fill_of_node(sim->dev,&fixture->provider)!=0)
			goto fail;
	return 0;
fail:
	sensor_sim_dt_used[slot]=false;
	return EINVAL;
}

void sensor_sim_dt_free(struct sensor_sim_dt*fixture){
	int slot;

	if(!fixture)
		return;
	for(slot=0;slot<ARRAY_SIZE(sensor_sim_dt_slots);slot++)
		if(fixture->tree_slot==&sensor_sim_dt_slots[slot]){
			sensor_sim_dt_used[slot]=false;
			break;
		}
}
