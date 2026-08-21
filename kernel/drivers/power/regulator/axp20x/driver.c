/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* X-Powers AXP209/AXP221 I2C PMIC driver. */

#define TAG "axp20x"
#include "axp20x.h"

static int axp20x_cleanup(axp20x_data*data){
	int first=0,r;
	if(!data)return 0;
	if((r=axp20x_unregister_adc(data))!=0&&!first)first=r;
	if((r=axp20x_unregister_rails(data))!=0&&!first)first=r;
	return first;
}

static int axp20x_probe(i2c_client*client,const i2c_device_id*id){
	axp20x_data*data;
	uint8_t status;
	int r;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->client=client;
	data->node=client->of_node;
	data->variant=client->of_match?
		(axp20x_variant)(uintptr_t)client->of_match->data:
		(axp20x_variant)(id?id->driver_data:0);
	if(data->variant!=AXP20X_VARIANT_209&&data->variant!=AXP20X_VARIANT_221){
		r=EINVAL;
		goto fail_free;
	}
	data->dev=(device){
		.of=client->of_node,
		.parent=client->adapter->dev,
		.status=DEVICE_STARTED,
	};
	strncpy(data->dev.id,client->name,sizeof(data->dev.id)-1);
	mutex_init(&data->lock,"axp20x-i2c");
	if((r=axp20x_read(data,AXP20X_PWR_INPUT_STATUS,&status))!=0)goto fail_free;
	client->data=data;
	if((r=axp20x_register_adc(data))!=0)goto fail;
	if((r=axp20x_register_rails(data))!=0)goto fail;
	dev_info(&data->dev,"AXP%u PMIC registered with %u regulator rails and %u ADC channels",
		data->variant==AXP20X_VARIANT_209?209U:221U,data->rail_count,data->adc.channels);
	return 0;
fail:
	if(axp20x_cleanup(data)){
		dev_warn(&data->dev,"cleanup after probe failure was incomplete");
		return 0;
	}
	client->data=NULL;
fail_free:
	free(data);
	return r;
}

static int axp20x_remove(i2c_client*client){
	axp20x_data*data=client?client->data:NULL;
	int r;
	if(!data)return 0;
	if((r=axp20x_cleanup(data))!=0)return r;
	client->data=NULL;
	free(data);
	return 0;
}

static const of_match axp20x_of_matches[]={
	{"x-powers,axp209",(void*)(uintptr_t)AXP20X_VARIANT_209},
	{"x-powers,axp221",(void*)(uintptr_t)AXP20X_VARIANT_221},
	{NULL,NULL},
};

static const i2c_device_id axp20x_ids[]={
	{.name="axp209",.driver_data=AXP20X_VARIANT_209},
	{.name="axp209_pmu",.driver_data=AXP20X_VARIANT_209},
	{.name="axp221",.driver_data=AXP20X_VARIANT_221},
	{.name="axp221_pmu",.driver_data=AXP20X_VARIANT_221},
	{.name=""},
};

static i2c_driver axp20x_driver={
	.name="axp20x-i2c",
	.id_table=axp20x_ids,
	.of_match_table=axp20x_of_matches,
	.probe=axp20x_probe,
	.remove=axp20x_remove,
};

static void axp20x_init(void){
	int r=i2c_register_driver(&axp20x_driver);
	if(r&&r!=EEXIST)log_warn("AXP20x I2C driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(axp20x_init);
