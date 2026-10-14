/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "scmi-smc"
#include"scmi-smc.h"
#include<kernel/core/log.h>

static scmi_clock*scmi_hw_clock(clk_hw*hw){
	return hw?(scmi_clock*)hw->private:NULL;
}

static int scmi_clock_config(scmi_clock*clock,bool enabled){
	uint8_t request[12];
	size_t length=8;
	if(!clock||!clock->transport)return EINVAL;
	scmi_put_le32(request,clock->id);
	scmi_put_le32(request+4,enabled?1U:0U);
	if((clock->transport->clock_protocol_version>>16)>=3U){
		scmi_put_le32(request+8,0);
		length=sizeof(request);
	}
	return scmi_xfer(clock->transport,SCMI_PROTOCOL_CLOCK,SCMI_CLOCK_CONFIG_SET,request,length,NULL,0,NULL);
}

static int scmi_clock_prepare(clk_hw*hw){
	return scmi_clock_config(scmi_hw_clock(hw),true);
}

static void scmi_clock_unprepare(clk_hw*hw){
	(void)scmi_clock_config(scmi_hw_clock(hw),false);
}

static int scmi_clock_is_enabled(clk_hw*hw){
	scmi_clock*clock=scmi_hw_clock(hw);
	uint8_t request[8];
	uint8_t response[24];
	size_t length;
	uint32_t version;
	int r;
	if(!clock||!clock->transport)return EINVAL;
	version=clock->transport->clock_protocol_version;
	scmi_put_le32(request,clock->id);
	if((version>>16)<3U){
		r=scmi_xfer(clock->transport,SCMI_PROTOCOL_CLOCK,SCMI_CLOCK_ATTRIBUTES,request,4,response,sizeof(response),&length);
		if(r)return r;
		if(length<4U)return EPROTO;
		return !!(scmi_get_le32(response)&BIT(0));
	}
	scmi_put_le32(request+4,0);
	r=scmi_xfer(clock->transport,SCMI_PROTOCOL_CLOCK,SCMI_CLOCK_CONFIG_GET,request,sizeof(request),response,sizeof(response),&length);
	if(r)return r;
	if(length<8)return EPROTO;
	return !!(scmi_get_le32(response+4)&BIT(0));
}

static uint64_t scmi_clock_get_rate(clk_hw*hw,uint64_t parent_rate){
	scmi_clock*clock=scmi_hw_clock(hw);
	uint8_t request[4];
	uint8_t response[8];
	size_t length;
	int r;
	(void)parent_rate;
	if(!clock||!clock->transport){
		SETERR(EINVAL);
		return 0;
	}
	scmi_put_le32(request,clock->id);
	r=scmi_xfer(clock->transport,SCMI_PROTOCOL_CLOCK,SCMI_CLOCK_RATE_GET,request,sizeof(request),response,sizeof(response),&length);
	if(r||length<sizeof(response)){
		SETERR(r?:EPROTO);
		return 0;
	}
	errno=0;
	return scmi_get_le64(response);
}

static int64_t scmi_clock_round_rate(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	(void)hw;
	(void)parent_rate;
	return rate>INT64_MAX?-ERANGE:(int64_t)rate;
}

static int scmi_clock_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	scmi_clock*clock=scmi_hw_clock(hw);
	uint8_t request[16];
	(void)parent_rate;
	if(!clock||!clock->transport)return EINVAL;
	scmi_put_le32(request,0);
	scmi_put_le32(request+4,clock->id);
	scmi_put_le64(request+8,rate);
	return scmi_xfer(clock->transport,SCMI_PROTOCOL_CLOCK,SCMI_CLOCK_RATE_SET,request,sizeof(request),NULL,0,NULL);
}

static const clk_ops scmi_clock_ops={
	.prepare=scmi_clock_prepare,
	.unprepare=scmi_clock_unprepare,
	.is_enabled=scmi_clock_is_enabled,
	.recalc_rate=scmi_clock_get_rate,
	.round_rate=scmi_clock_round_rate,
	.set_rate=scmi_clock_set_rate,
};

static int scmi_clock_attributes(scmi_smc_data*data,uint32_t id,char*name,size_t name_size){
	uint8_t request[4];
	uint8_t response[24];
	size_t length;
	int r;
	scmi_put_le32(request,id);
	r=scmi_xfer(data,SCMI_PROTOCOL_CLOCK,SCMI_CLOCK_ATTRIBUTES,request,sizeof(request),response,sizeof(response),&length);
	if(r)return r;
	if(length<20U)return EPROTO;
	if(name&&name_size){
		size_t copy=MIN((size_t)16,name_size-1U);
		memcpy(name,response+4,copy);
		name[copy]=0;
	}
	return 0;
}

int scmi_unpublish_clocks(scmi_smc_data *data)
{
	clk_hw **active = data->clock_hws;
	bool removed = data->clock_provider.registered;
	bool subset = false, any = false;
	unsigned int i;
	int r = 0;

	for (i = 0; i < data->num_clocks; i++) {
		if (!data->clock_hws[i])
			continue;
		if (data->clocks[i].registered)
			any = true;
		else
			subset = true;
	}
	if (any && subset) {
		active = zalloc(data->num_clocks * sizeof(*active));
		if (!active)
			return ENOMEM;
		for (i = 0; i < data->num_clocks; i++)
			if (data->clocks[i].registered)
				active[i] = data->clock_hws[i];
	}
	if (removed) {
		r = clk_provider_unregister(&data->clock_provider);
		if (r)
			goto out;
	}
	if (any) {
		r = clk_hw_bulk_unregister(active, data->num_clocks);
		if (r) {
			if (removed) {
				int rr = scmi_publish_clocks(data);

				if (rr)
					r = rr;
			}
			goto out;
		}
	}
	for (i = 0; i < data->num_clocks; i++)
		data->clocks[i].registered = false;
out:
	if (active != data->clock_hws)
		free(active);
	return r;
}

int scmi_publish_clocks(scmi_smc_data *data)
{
	unsigned int i;
	int r;

	for (i = 0; i < data->num_clocks; i++) {
		if (!data->clock_hws[i] || data->clocks[i].registered)
			continue;
		r = clk_hw_register(data->clock_hws[i]);
		if (r)
			return r;
		data->clocks[i].registered = true;
	}
	return data->clock_provider.registered || !data->registered_clocks ? 0 :
		clk_provider_register(&data->clock_provider);
}

int scmi_unregister_clocks(scmi_smc_data *data)
{
	unsigned int i;
	bool registered = false;
	int r;

	if (!data)
		return EINVAL;
	for (i = 0; i < data->num_clocks; i++)
		registered |= data->clocks[i].registered;
	if (data->clock_provider.registered || registered) {
		r = scmi_unpublish_clocks(data);
		if (r)
			return r;
	}
	free(data->clock_hws);
	data->clock_hws = NULL;
	free(data->clocks);
	data->clocks = NULL;
	data->num_clocks = 0;
	data->registered_clocks = 0;
	data->clock_protocol_version = 0;
	return 0;
}

int scmi_register_clocks(scmi_smc_data*data){
	uint8_t response[4];
	uint32_t cells;
	uint32_t version=0;
	size_t length;
	unsigned count;
	int r;
	if(!data||!data->clock_node_valid)return 0;
	if(data->transport_type==SCMI_TRANSPORT_VIRTIO)cells=1;
	else if(of_read_u32(&data->clock_node,"#clock-cells",&cells)<0||cells!=1)return EINVAL;
	if((r=scmi_protocol_version(data,SCMI_PROTOCOL_CLOCK,&version))!=0)return r;
	data->clock_protocol_version=version;
	r=scmi_xfer(data,SCMI_PROTOCOL_CLOCK,SCMI_PROTOCOL_ATTRIBUTES,NULL,0,response,sizeof(response),&length);
	if(r)return r;
	if(length<sizeof(response))return EPROTO;
	count=(unsigned)response[0]|((unsigned)response[1]<<8);
	if(!count||count>SCMI_MAX_CLOCKS)return ERANGE;
	data->clocks=zalloc(sizeof(*data->clocks)*count);
	data->clock_hws=zalloc(sizeof(*data->clock_hws)*count);
	if(!data->clocks||!data->clock_hws){
		r=ENOMEM;
		goto fail;
	}
	data->num_clocks=count;
	for(unsigned i=0;i<count;i++){
		scmi_clock*clock=&data->clocks[i];
		clock->transport=data;
		clock->id=i;
		if((r=scmi_clock_attributes(data,i,clock->name,sizeof(clock->name)))!=0){
			dev_warn(data->dev,"SCMI clock %u attributes failed: %s",i,strerror(r));
			continue;
		}
		if(!clock->name[0])snprintf(clock->name,sizeof(clock->name),"scmi-clock-%u",i);
		clock->hw=(clk_hw){
			.name=clock->name,
			.ops=&scmi_clock_ops,
			.private=clock,
		};
		if((r=clk_hw_register(&clock->hw))!=0){
			dev_warn(data->dev,"SCMI clock %u registration failed: %s",i,strerror(r));
			continue;
		}
		clock->registered=true;
		data->clock_hws[i]=&clock->hw;
		data->registered_clocks++;
	}
	if(!data->registered_clocks){
		r=ENODEV;
		goto fail;
	}
	data->clock_provider=(clk_provider){
		.dev=data->dev,
		.of_fdt=data->transport_type==SCMI_TRANSPORT_VIRTIO?NULL:of_node_get_fdt(&data->clock_node),
		.of_node=data->transport_type==SCMI_TRANSPORT_VIRTIO?-1:data->clock_node.node,
		.of_node_valid=data->transport_type!=SCMI_TRANSPORT_VIRTIO,
		.clocks=data->clock_hws,
		.num_clocks=count,
		.clock_cells=1,
	};
	if((r=clk_provider_register(&data->clock_provider))!=0)goto fail;
	dev_info(data->dev,"SCMI clock protocol %u.%u: %u/%u clocks",version>>16,version&0xffff,data->registered_clocks,count);
	return 0;
fail:
	{
		int cleanup = scmi_unregister_clocks(data);

		if (cleanup) {
			data->dev->remove_pending = true;
			return cleanup;
		}
	}
	return r;
}
