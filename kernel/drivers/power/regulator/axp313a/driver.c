/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "axp313a"
#include "axp313a-regulator.h"
#include<kernel/core/of.h>

static bool axp313a_node_name_equal(const char*node,size_t length,const char*name){
	size_t i,name_length=strlen(name);
	for(i=0;i<length&&node[i]!='@';i++);
	if(i!=name_length)return false;
	for(size_t j=0;j<i;j++){
		char a=node[j],b=name[j];
		if(a>='A'&&a<='Z')a=(char)(a-'A'+'a');
		if(b>='A'&&b<='Z')b=(char)(b-'A'+'a');
		if(a!=b)return false;
	}
	return true;
}

static int axp313a_find_regulator_node(axp313a_data*data,const char*name,of_node*out){
	fdt tree=of_node_get_fdt(&data->node);
	int regulators,child,length;
	const char*node_name;
	if(unlikely(!tree||!name||!out))return EINVAL;
	regulators=of_subnode_offset(tree,data->node.node,"regulators");
	if(regulators<0)return ENOENT;
	for(child=fdt_first_subnode(tree,regulators);child>=0;child=fdt_next_subnode(tree,child)){
		if(!fdt_is_enabled(tree,child))continue;
		if(!(node_name=fdt_get_name(tree,child,&length))||length<=0)continue;
		if(!axp313a_node_name_equal(node_name,(size_t)length,name))continue;
		*out=(of_node){.fdt=data->node.fdt,.node=child};
		return 0;
	}
	return ENOENT;
}

static int axp313a_unregister_rails(axp313a_data*data){
	regulator_dev*rdevs[AXP313A_MAX_RAILS];
	int r;
	if(unlikely(!data))return EINVAL;
	for(unsigned i=0;i<data->rail_count;i++)rdevs[i]=data->rails[i].rdev;
	if(data->rail_count&&(r=regulator_bulk_unregister(rdevs,data->rail_count))!=0)return r;
	for(unsigned i=0;i<data->rail_count;i++)data->rails[i].rdev=NULL;
	data->rail_count=0;
	return 0;
}

static int axp313a_register_rails(axp313a_data*data){
	regulator_config config;
	of_node node;
	uint8_t mode=0;
	int r,last_error=0;
	if(data->variant==AXP323_VARIANT&&(r=axp313a_read(data,AXP323_DCDC_MODE_CONTROL2,&mode))!=0)return r;
	for(unsigned i=0;i<ARRAY_SIZE(axp313a_rails);i++){
		const axp313a_rail_info*info=&axp313a_rails[i];
		axp313a_rail*rail;
		/* On AXP323 this bit makes DCDC2 a slave of another buck. */
		if(data->variant==AXP323_VARIANT&&i==1&&(mode&BIT(1)))continue;
		if(axp313a_find_regulator_node(data,info->name,&node)!=0)continue;
		rail=&data->rails[data->rail_count];
		rail->pmic=data,rail->info=info;
		rail->desc=(regulator_desc){
			.name=info->name,
			.supply_name=info->supply,
			.ops=&axp313a_ops,
			.n_voltages=info->n_voltages,
			.fixed_uV=info->fixed_uV,
		};
		memzero(&config,sizeof(config));
		config.dev=data->dev;
		config.of_node=&node;
		config.supply_of_node=&data->node;
		config.driver_data=rail;
		if(!(rail->rdev=regulator_register(&rail->desc,&config))){
			r=errno?:EIO,last_error=r;
			log_warn("failed to register %s: %s",info->name,strerror(r));
			goto fail;
		}
		data->rail_count++;
	}
	return data->rail_count?0:(last_error?:ENOENT);

fail:
	{
		int cleanup=axp313a_unregister_rails(data);
		return cleanup?:r;
	}
}

static int axp313a_cleanup(axp313a_data*data){
	int r;
	if((r=axp313a_stop_pek(data))!=0)return r;
	if((r=axp313a_unregister_poweroff(data))!=0)return r;
	return axp313a_unregister_rails(data);
}

static int axp313a_probe(i2c_client*client,const i2c_device_id*id){
	axp313a_data*data;
	uint8_t value;
	int r;
	if(unlikely(!client||client->data||!client->adapter||!client->adapter->dev))
		return EINVAL;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client,data->dev=client->adapter->dev,data->node=client->of_node;
	data->variant=client->of_match?
		(axp313a_variant)(uintptr_t)client->of_match->data:
		(axp313a_variant)(id?id->driver_data:0);
	if(data->variant!=AXP313A_VARIANT&&data->variant!=AXP323_VARIANT){
		r=EINVAL;
		goto fail_free;
	}
	mutex_init(&data->lock,"axp313a-i2c");
	client->data=data;
	if((r=axp313a_read(data,0x00,&value))!=0)goto fail;
	if((r=axp313a_init_irqs(data))!=0)goto fail;
	if((r=axp313a_register_rails(data))!=0)goto fail;
	if((r=axp313a_register_poweroff(data))!=0)goto fail;
	if((r=axp313a_start_pek(data))!=0)goto fail;
	log_info(
		"%s registered %u regulator rails%s PEK input at 0x%02x",
		client->name,data->rail_count,data->pek_input_registered?" and":" without",client->addr
	);
	return 0;

fail:
	{
		int cleanup=axp313a_cleanup(data);
		if(cleanup){
			log_warn("keep failed %s state because rollback failed: %s",client->name,strerror(cleanup));
			return 0;
		}
		client->data=NULL;
	}
fail_free:
	free(data);
	return r;
}

static int axp313a_remove(i2c_client*client){
	axp313a_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=axp313a_cleanup(data))!=0)return r;
	client->data=NULL,data->client=NULL;
	free(data);
	return 0;
}

static const of_match axp313a_matches[]={
	{"x-powers,axp313a",(void*)(uintptr_t)AXP313A_VARIANT},
	{"x-powers,axp323",(void*)(uintptr_t)AXP323_VARIANT},
	{NULL,NULL},
};
static const i2c_device_id axp313a_ids[]={
	{"axp313a",AXP313A_VARIANT},
	{"axp323",AXP323_VARIANT},
	{{0},0},
};
static i2c_driver axp313a_driver={
	.name="axp313a-regulator",
	.id_table=axp313a_ids,
	.of_match_table=axp313a_matches,
	.probe=axp313a_probe,
	.remove=axp313a_remove,
};

static void axp313a_init(void){
	int r=i2c_register_driver(&axp313a_driver);
	if(r&&r!=EEXIST)log_warn("driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(axp313a_init);
