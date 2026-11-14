#define TAG "rk8xx"
#include "rk8xx-private.h"
#include<kernel/core/of.h>

static int find_regulator_node(rk8xx_data*data,const char*name,of_node*out){
	fdt tree=of_node_get_fdt(&data->node);
	int regulators,child,len;
	const char*node_name;
	if(!tree)return ENODEV;
	regulators=of_subnode_offset(tree,data->node.node,"regulators");
	if(regulators<0)return ENOENT;
	for(
		child=fdt_first_subnode(tree,regulators);child>=0;
		child=fdt_next_subnode(tree,child)
	){
		if(!fdt_is_enabled(tree,child))continue;
		if(!(node_name=fdt_get_name(tree,child,&len))||len<=0)continue;
		if(!rk8xx_node_name_equal(node_name,(size_t)len,name))continue;
		*out=(of_node){.fdt=data->node.fdt,.node=child};
		return 0;
	}
	return ENOENT;
}

int rk8xx_unregister_rails(rk8xx_data*data){
	regulator_dev*rdevs[RK8XX_MAX_RAILS];
	int r;
	if(!data)return EINVAL;
	for(unsigned i=0;i<data->rail_count;i++)rdevs[i]=data->rails[i].rdev;
	if(
		data->rail_count&&
		(r=regulator_bulk_unregister(rdevs,data->rail_count))!=0
	)return r;
	for(unsigned i=0;i<data->rail_count;i++)data->rails[i].rdev=NULL;
	data->rail_count=0;
	return 0;
}

int rk8xx_register_rails(rk8xx_data*data){
	const rk8xx_rail_info*infos;
	regulator_config config;
	of_node node;
	unsigned count,i;
	int r,last_error=0,cleanup;
	uint32_t initial_mode=0;
	rk8xx_variant_rails(data->variant,&infos,&count);
	if(!infos||!count||count>RK8XX_MAX_RAILS)return EINVAL;
	for(i=0;i<count;i++){
		rk8xx_rail*rail;
		if(find_regulator_node(data,infos[i].name,&node)!=0)continue;
		rail=&data->rails[data->rail_count];
		rail->pmic=data;
		rail->info=&infos[i];
		rail->desc=(regulator_desc){
			.name=infos[i].name,
			.supply_name=infos[i].supply,
			.ops=&rk8xx_ops,
			.n_voltages=infos[i].n_voltages,
			.min_uV=infos[i].min_uV,
			.uV_step=infos[i].step_uV,
		};
		memzero(&config,sizeof(config));
		config.dev=data->dev;
		config.of_node=&node;
		config.supply_of_node=&data->node;
		config.driver_data=rail;
		if(!(rail->rdev=regulator_register(&rail->desc,&config))){
			r=errno?:EIO;
			log_warn("failed to register %s: %s",infos[i].name,strerror(r));
			last_error=r;
			goto fail;
		}
		if(!of_read_u32(&node,"regulator-initial-mode",&initial_mode)){
			unsigned mode=initial_mode==1?REGULATOR_MODE_FAST:
				(initial_mode==2?REGULATOR_MODE_NORMAL:
				REGULATOR_MODE_INVALID);
			if(mode&&(r=rk8xx_set_mode(rail->rdev,mode))!=0&&r!=ENOTSUP){
				log_warn(
					"failed to set %s initial mode: %s",
					infos[i].name,strerror(r)
				);
			}
		}
		data->rail_count++;
	}
	if(data->rail_count)return 0;
	return last_error?:ENOENT;
	fail:
	cleanup=rk8xx_unregister_rails(data);
	return cleanup?:r;
}

static int rk8xx_release(rk8xx_data*data){
	int r;
	if(!data)return EINVAL;
	if((r=rk8xx_unregister_parent_irq(data))!=0)return r;
	if((r=rk817_unregister_charger(data))!=0)return r;
	if((r=rk8xx_unregister_pwrkey(data))!=0)return r;
	if((r=rk8xx_unregister_rtc(data))!=0)return r;
	if((r=rk8xx_unregister_system_controller(data))!=0)return r;
	if((r=rk8xx_unregister_pins(data))!=0)return r;
	if((r=rk8xx_unregister_clocks(data))!=0)return r;
	return rk8xx_unregister_rails(data);
}

static int rk8xx_i2c_probe(i2c_client*client,const i2c_device_id*id){
	rk8xx_data*data;
	int r;
	if(!client||client->data||!client->adapter||!client->adapter->dev)return EINVAL;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->variant=client->of_match?
		(enum rk8xx_variant)(uintptr_t)client->of_match->data:
		(enum rk8xx_variant)(id?id->driver_data:0);
	data->i2c=client;
	data->dev=client->adapter->dev;
	data->node=client->of_node;
	client->data=data;
	mutex_init(&data->lock,"rk8xx-i2c");
	if((r=rk8xx_pre_init(data))!=0)goto fail;
	if((r=rk8xx_register_rails(data))!=0)goto fail;
	if((r=rk8xx_register_clocks(data))!=0)goto fail;
	if((r=rk8xx_register_pins(data))!=0)goto fail;
	if((r=rk8xx_apply_default_pins(data))!=0)goto fail;
	if((r=rk8xx_register_system_controller(data))!=0)goto fail;
	if((r=rk8xx_register_rtc(data))!=0)
		log_warn("%s RTC registration failed: %s",client->name,strerror(r));
	if((r=rk817_register_charger(data))!=0)
		log_warn("%s charger cell registration failed: %s",client->name,strerror(r));
	if((r=rk8xx_register_pwrkey(data))!=0)goto fail;
	if((r=rk8xx_register_parent_irq(data))!=0)goto fail;
	log_info(
		"%s registered %u regulator rails, %u clocks, %u GPIOs,%s charger and%s power key",
		client->name,data->rail_count,data->clock_count,data->gpio.ngpio,
		data->charger?"":" no",
		data->pwrkey_registered?"":" no"
	);
	return 0;
	fail:
	{
		int cleanup=rk8xx_release(data);
		if(cleanup){
			log_warn(
				"keep failed %s state because rollback failed: %s",
				client->name,strerror(cleanup)
			);
			/* Keep the bus binding so remove can retry ownership teardown. */
			return 0;
		}
		client->data=NULL;
		free(data);
		return r;
	}
}

static int rk806_spi_probe(spi_device*spi,const spi_device_id*id){
	rk8xx_data*data;
	int r;
	(void)id;
	if(!spi||spi->data||!spi->controller||!spi->controller->dev)return EINVAL;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->variant=RK806;
	data->spi=spi;
	data->dev=spi->controller->dev;
	data->node=spi->of_node;
	spi->data=data;
	mutex_init(&data->lock,"rk806-spi");
	if((r=rk8xx_pre_init(data))!=0)goto fail;
	if((r=rk8xx_register_rails(data))!=0)goto fail;
	if((r=rk8xx_register_clocks(data))!=0)goto fail;
	if((r=rk8xx_register_pins(data))!=0)goto fail;
	if((r=rk8xx_apply_default_pins(data))!=0)goto fail;
	if((r=rk8xx_register_system_controller(data))!=0)goto fail;
	if((r=rk8xx_register_pwrkey(data))!=0)goto fail;
	if((r=rk8xx_register_parent_irq(data))!=0)goto fail;
	log_info(
		"rk806 registered %u regulator rails, %u clocks, %u GPIOs and%s power key",
		data->rail_count,data->clock_count,data->gpio.ngpio,
		data->pwrkey_registered?"":" no"
	);
	return 0;
	fail:
	{
		int cleanup=rk8xx_release(data);
		if(cleanup){
			log_warn(
				"keep failed rk806 state because rollback failed: %s",
				strerror(cleanup)
			);
			/* Keep the bus binding so remove can retry ownership teardown. */
			return 0;
		}
		spi->data=NULL;
		free(data);
		return r;
	}
}

static int rk8xx_i2c_remove(i2c_client*client){
	rk8xx_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=rk8xx_release(data))!=0)return r;
	client->data=NULL;
	data->i2c=NULL;
	free(data);
	return 0;
}

static int rk806_spi_remove(spi_device*spi){
	rk8xx_data*data=spi?spi->data:NULL;
	int r;
	if(!data)return 0;
	if((r=rk8xx_release(data))!=0)return r;
	spi->data=NULL;
	data->spi=NULL;
	free(data);
	return 0;
}

static const of_match rk8xx_i2c_matches[]={
	{"rockchip,rk801",(void*)(uintptr_t)RK801},
	{"rockchip,rk805",(void*)(uintptr_t)RK805},
	{"rockchip,rk806",(void*)(uintptr_t)RK806},
	{"rockchip,rk808",(void*)(uintptr_t)RK808},
	{"rockchip,rk809",(void*)(uintptr_t)RK809},
	{"rockchip,rk816",(void*)(uintptr_t)RK816},
	{"rockchip,rk817",(void*)(uintptr_t)RK817},
	{"rockchip,rk818",(void*)(uintptr_t)RK818},
	{NULL,NULL},
};
static const i2c_device_id rk8xx_i2c_ids[]={
	{"rk801",RK801},
	{"rk805",RK805},
	{"rk806",RK806},
	{"rk808",RK808},
	{"rk809",RK809},
	{"rk816",RK816},
	{"rk817",RK817},
	{"rk818",RK818},
	{{0},0},
};
static i2c_driver rk8xx_i2c_driver={
	.name="rk8xx-i2c",
	.id_table=rk8xx_i2c_ids,
	.of_match_table=rk8xx_i2c_matches,
	.probe=rk8xx_i2c_probe,
	.remove=rk8xx_i2c_remove,
};

static const of_match rk806_spi_matches[]={
	{"rockchip,rk806",(void*)(uintptr_t)RK806},
	{NULL,NULL},
};
static const spi_device_id rk806_spi_ids[]={
	{"rk806",RK806},
	{{0},0},
};
static spi_driver rk806_spi_driver={
	.name="rk8xx-spi",
	.id_table=rk806_spi_ids,
	.of_match_table=rk806_spi_matches,
	.probe=rk806_spi_probe,
	.remove=rk806_spi_remove,
};

static void rk8xx_init(void){
	int r=i2c_register_driver(&rk8xx_i2c_driver);
	if(r&&r!=EEXIST)log_warn("I2C registration failed: %s",strerror(r));
	r=spi_register_driver(&rk806_spi_driver);
	if(r&&r!=EEXIST)log_warn("SPI registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(rk8xx_init);
