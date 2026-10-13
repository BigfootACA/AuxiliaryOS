/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "scmi-smc"
#include"scmi-smc.h"
#include<kernel/core/log.h>

static int scmi_find_protocol(scmi_smc_data*data,uint32_t protocol,of_node*out){
	fdt tree=of_node_get_fdt(&data->dev->of);
	uint32_t value;
	int child;
	if(!tree||!out)return EINVAL;
	for(child=fdt_first_subnode(tree,data->dev->of.node);child>=0;child=fdt_next_subnode(tree,child)){
		if(!fdt_is_enabled(tree,child)||fdt_getprop_u32(tree,child,"reg",0,&value)<0||value!=protocol)continue;
		*out=(of_node){.fdt=data->dev->of.fdt,.node=child};
		return 0;
	}
	return ENOENT;
}

static int scmi_smc_probe(device*dev){
	scmi_smc_data*data;
	uint32_t smc_id;
	bool mailbox;
	int r;
	if(unlikely(!dev||!(data=dev->data)))return EINVAL;
	mailbox=of_is_compatible(&dev->of,"arm,scmi");
	memzero(data,sizeof(*data));
	data->dev=dev;
	data->transport_type=mailbox?SCMI_TRANSPORT_MAILBOX:SCMI_TRANSPORT_SMC;
	if(!mailbox){
		if(of_read_u32(&dev->of,"arm,smc-id",&smc_id)<0)return EINVAL;
		data->smc_id=smc_id;
	}
	mutex_init(&data->lock,mailbox?"scmi-mailbox":"scmi-smc");
	if((r=scmi_map_tx_shmem(data))!=0)return r;
	if(mailbox){
		if((r=scmi_setup_mailbox(data))!=0)goto fail;
	}else if(of_is_compatible(&dev->of,"arm,scmi-smc-param")){
		if(data->shmem_phys>>44){
			r=ERANGE;
			goto fail;
		}
		data->parameter1=data->shmem_phys>>12;
		data->parameter2=data->shmem_phys&0xfffU;
	}else if(of_is_compatible(&dev->of,"qcom,scmi-smc")){
		uint8_t cap[8];
		if(data->shmem_size<SCMI_SHMEM_PAYLOAD+8U){
			r=ERANGE;
			goto fail;
		}
		scmi_shmem_read(data,(unsigned)(data->shmem_size-8U),cap,sizeof(cap));
		data->parameter1=scmi_get_le64(cap);
	}
	data->power_node_valid=scmi_find_protocol(data,SCMI_PROTOCOL_POWER,&data->power_node)==0;
	data->clock_node_valid=scmi_find_protocol(data,SCMI_PROTOCOL_CLOCK,&data->clock_node)==0;
	data->reset_node_valid=scmi_find_protocol(data,SCMI_PROTOCOL_RESET,&data->reset_node)==0;
	if(!data->power_node_valid&&!data->clock_node_valid&&!data->reset_node_valid){
		r=ENODEV;
		goto fail;
	}
	if((r=scmi_register_clocks(data))!=0)goto fail;
	if((r=scmi_register_resets(data))!=0)goto fail_clocks;
	if((r=scmi_register_power_domains(data))!=0)goto fail_resets;
	dev_info(dev,"SCMI %s transport at 0x%"FMT_H64,mailbox?"mailbox":"SMC",data->shmem_phys);
	return 0;
fail_resets:
	if(data->reset_controller.registered)(void)reset_controller_unregister(&data->reset_controller);
fail_clocks:
	(void)scmi_unregister_clocks(data);
fail:
	(void)scmi_unregister_power_domains(data);
	scmi_release_transport(data);
	return r;
}

static int scmi_smc_remove(device*dev){
	scmi_smc_data*data;
	bool power_removed=false;
	bool reset_removed=false;
	int r;
	if(unlikely(!dev||!(data=dev->data)||data->dev!=dev))return EINVAL;
	if(data->power_provider.registered){
		if((r=power_domain_provider_unregister(&data->power_provider))!=0)return r;
		power_removed=true;
	}
	if(data->reset_controller.registered){
		if((r=reset_controller_unregister(&data->reset_controller))!=0){
			if(power_removed&&power_domain_provider_register(&data->power_provider)!=0)
				dev_err(dev,"failed to restore SCMI power provider");
			return r;
		}
		reset_removed=true;
	}
	if((r=scmi_unregister_clocks(data))!=0){
		int reset_restore=0;
		int power_restore=0;
		if(reset_removed&&(reset_restore=reset_controller_register(&data->reset_controller))!=0)
			dev_err(dev,"failed to restore SCMI reset provider: %s",strerror(reset_restore));
		if(power_removed&&(power_restore=power_domain_provider_register(&data->power_provider))!=0)
			dev_err(dev,"failed to restore SCMI power provider: %s",strerror(power_restore));
		if(reset_restore)return reset_restore;
		if(power_restore)return power_restore;
		return r;
	}
	if((r=scmi_unregister_power_domains(data))!=0)return r;
	scmi_release_transport(data);
	memzero(data,sizeof(*data));
	return 0;
}

static of_match scmi_smc_matches[]={
	{"arm,scmi",NULL},
	{"arm,scmi-smc",NULL},
	{"arm,scmi-smc-param",NULL},
	{"qcom,scmi-smc",NULL},
	{NULL,NULL},
};

static driver scmi_smc_driver={
	.id="scmi",
	.name="ARM SCMI SMC/mailbox transport",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(scmi_smc_data),
	.probe=scmi_smc_probe,
	.remove=scmi_smc_remove,
	.of=scmi_smc_matches,
};

REGISTER_DRIVER(scmi_smc_driver);
