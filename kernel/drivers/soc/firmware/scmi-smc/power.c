/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "scmi-smc"
#include"scmi-smc.h"
#include<kernel/core/log.h>

static int scmi_power_set_state(scmi_power*power,uint32_t state){
	uint8_t request[12];
	if(unlikely(!power||!power->transport))return EINVAL;
	scmi_put_le32(request,0);
	scmi_put_le32(request+4,power->domain.id);
	scmi_put_le32(request+8,state);
	return scmi_xfer(power->transport,SCMI_PROTOCOL_POWER,SCMI_POWER_STATE_SET,request,sizeof(request),NULL,0,NULL);
}

static int scmi_power_on(power_domain*domain){
	return scmi_power_set_state(domain?domain->private:NULL,SCMI_POWER_GENERIC_ON);
}

static int scmi_power_off(power_domain*domain){
	return scmi_power_set_state(domain?domain->private:NULL,SCMI_POWER_GENERIC_OFF);
}

static const power_domain_ops scmi_power_ops={
	.power_on=scmi_power_on,
	.power_off=scmi_power_off,
};

static int scmi_power_get_state(scmi_smc_data*data,uint32_t id,uint32_t*state){
	uint8_t request[4];
	uint8_t response[4];
	size_t length;
	int r;
	if(unlikely(!data||!state))return EINVAL;
	scmi_put_le32(request,id);
	r=scmi_xfer(data,SCMI_PROTOCOL_POWER,SCMI_POWER_STATE_GET,request,sizeof(request),response,sizeof(response),&length);
	if(r)return r;
	if(length<sizeof(response))return EPROTO;
	*state=scmi_get_le32(response);
	return 0;
}

static int scmi_power_get_attributes(scmi_smc_data*data,uint32_t id,char*name,size_t name_size){
	uint8_t request[4];
	uint8_t response[20];
	size_t length;
	int r;
	if(unlikely(!data||!name||!name_size))return EINVAL;
	scmi_put_le32(request,id);
	r=scmi_xfer(data,SCMI_PROTOCOL_POWER,SCMI_POWER_DOMAIN_ATTRIBUTES,request,sizeof(request),response,sizeof(response),&length);
	if(r)return r;
	if(length<sizeof(response))return EPROTO;
	memzero(name,name_size);
	memcpy(name,response+4,MIN((size_t)16,name_size-1U));
	return 0;
}

int scmi_unregister_power_domains(scmi_smc_data*data){
	int r;
	if(!data)return EINVAL;
	if(data->power_provider.registered&&(r=power_domain_provider_unregister(&data->power_provider))!=0)return r;
	free(data->power_domain_ptrs);
	data->power_domain_ptrs=NULL;
	free(data->power_domains);
	data->power_domains=NULL;
	data->num_power_domains=0;
	memzero(&data->power_provider,sizeof(data->power_provider));
	return 0;
}

int scmi_register_power_domains(scmi_smc_data*data){
	uint8_t response[16];
	uint32_t cells;
	uint32_t version=0;
	size_t length;
	unsigned count;
	int r;
	if(!data||!data->power_node_valid)return 0;
	if(data->transport_type==SCMI_TRANSPORT_VIRTIO)cells=1;
	else if(of_read_u32(&data->power_node,"#power-domain-cells",&cells)<0||cells!=1)return EINVAL;
	if((r=scmi_protocol_version(data,SCMI_PROTOCOL_POWER,&version))!=0)return r;
	r=scmi_xfer(data,SCMI_PROTOCOL_POWER,SCMI_PROTOCOL_ATTRIBUTES,NULL,0,response,sizeof(response),&length);
	if(r)return r;
	if(length<sizeof(response))return EPROTO;
	count=scmi_get_le32(response)&0xffffU;
	if(!count||count>SCMI_MAX_POWER_DOMAINS)return ERANGE;
	if((size_t)count>SIZE_MAX/sizeof(*data->power_domains)||
		(size_t)count>SIZE_MAX/sizeof(*data->power_domain_ptrs))return EOVERFLOW;
	data->power_domains=zalloc((size_t)count*sizeof(*data->power_domains));
	data->power_domain_ptrs=zalloc((size_t)count*sizeof(*data->power_domain_ptrs));
	if(!data->power_domains||!data->power_domain_ptrs){
		r=ENOMEM;
		goto fail;
	}
	data->num_power_domains=count;
	for(unsigned i=0;i<count;i++){
		scmi_power*power=&data->power_domains[i];
		uint32_t state;
		power->transport=data;
		if((r=scmi_power_get_attributes(data,i,power->name,sizeof(power->name)))!=0)goto fail;
		if(!power->name[0])snprintf(power->name,sizeof(power->name),"scmi-power-%u",i);
		if((r=scmi_power_get_state(data,i,&state))!=0)goto fail;
		power->domain=(power_domain){
			.name=power->name,
			.id=i,
			.ops=&scmi_power_ops,
			.private=power,
			.powered=state==SCMI_POWER_GENERIC_ON,
		};
		data->power_domain_ptrs[i]=&power->domain;
	}
	data->power_provider=(power_domain_provider){
		.dev = data->transport_type == SCMI_TRANSPORT_VIRTIO ?
			&data->power_owner : data->dev,
		.domains=data->power_domain_ptrs,
		.num_domains=count,
		.power_domain_cells=1,
		.xlate=power_domain_simple_xlate,
		.of_fdt=data->transport_type==SCMI_TRANSPORT_VIRTIO?NULL:of_node_get_fdt(&data->power_node),
		.of_node=data->transport_type==SCMI_TRANSPORT_VIRTIO?-1:data->power_node.node,
		.of_node_valid=data->transport_type!=SCMI_TRANSPORT_VIRTIO,
	};
	if((r=power_domain_provider_register(&data->power_provider))!=0)goto fail;
	dev_info(data->dev,"SCMI power protocol %u.%u: %u domains",version>>16,version&0xffff,count);
	return 0;
fail:
	(void)scmi_unregister_power_domains(data);
	return r;
}
