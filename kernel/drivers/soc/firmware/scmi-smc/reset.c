/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "scmi-smc"
#include"scmi-smc.h"
#include<kernel/core/log.h>

static int scmi_reset_command(reset_controller*controller,uint32_t id,uint32_t flags){
	scmi_smc_data*data=controller?controller->private:NULL;
	uint8_t request[12];
	if(!data||id>=controller->count)return EINVAL;
	scmi_put_le32(request,id);
	scmi_put_le32(request+4,flags);
	scmi_put_le32(request+8,0);
	return scmi_xfer(data,SCMI_PROTOCOL_RESET,SCMI_RESET_COMMAND,request,sizeof(request),NULL,0,NULL);
}

static int scmi_reset_assert(reset_controller*controller,uint32_t id){
	return scmi_reset_command(controller,id,BIT(1));
}

static int scmi_reset_deassert(reset_controller*controller,uint32_t id){
	return scmi_reset_command(controller,id,0);
}

static int scmi_reset_autonomous(reset_controller*controller,uint32_t id){
	return scmi_reset_command(controller,id,BIT(0));
}

static const reset_controller_ops scmi_reset_ops={
	.assert_reset=scmi_reset_assert,
	.deassert_reset=scmi_reset_deassert,
	.reset=scmi_reset_autonomous,
};

int scmi_register_resets(scmi_smc_data*data){
	uint8_t response[4];
	uint32_t cells;
	uint32_t version=0;
	size_t length;
	unsigned count;
	int r;
	if(!data||!data->reset_node_valid)return 0;
	if(data->transport_type==SCMI_TRANSPORT_VIRTIO)cells=1;
	else if(of_read_u32(&data->reset_node,"#reset-cells",&cells)<0||cells!=1)return EINVAL;
	if((r=scmi_protocol_version(data,SCMI_PROTOCOL_RESET,&version))!=0)return r;
	r=scmi_xfer(data,SCMI_PROTOCOL_RESET,SCMI_PROTOCOL_ATTRIBUTES,NULL,0,response,sizeof(response),&length);
	if(r)return r;
	if(length<sizeof(response))return EPROTO;
	count=scmi_get_le32(response)&0xffffU;
	if(!count)return ENODEV;
	data->reset_controller=(reset_controller){
		.dev=data->dev,
		.of_fdt=data->transport_type==SCMI_TRANSPORT_VIRTIO?NULL:of_node_get_fdt(&data->reset_node),
		.of_node=data->transport_type==SCMI_TRANSPORT_VIRTIO?-1:data->reset_node.node,
		.of_node_valid=data->transport_type!=SCMI_TRANSPORT_VIRTIO,
		.ops=&scmi_reset_ops,
		.count=count,
		.private=data,
	};
	if((r=reset_controller_register(&data->reset_controller))!=0)return r;
	dev_info(data->dev,"SCMI reset protocol %u.%u: %u domains",version>>16,version&0xffff,count);
	return 0;
}
