/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "axp20x"
#include "axp20x.h"

static const mfd_cell axp20x_cells[]={
	{.driver_id="axp20x-adc",.of_compatible="x-powers,axp209-adc"},
	{.driver_id="axp20x-adc",.of_compatible="x-powers,axp221-adc"},
};

static int axp20x_remove(device*dev){
	axp20x_data*data=dev?dev->data:NULL;
	int r;
	if(!data)return EINVAL;
	if((r=mfd_remove_devices(dev))!=0)return r;
	if((r=axp20x_unregister_rails(data))!=0)return r;
	if(data->bus.client&&(r=i2c_device_release(&data->bus))!=0)return r;
	data->client=NULL;
	return 0;
}

static int axp20x_probe(device*dev){
	axp20x_data*data=dev?dev->data:NULL;
	uint8_t status;
	int r,cleanup;
	if(!data||!dev->of.match)return EINVAL;
	data->dev=dev;
	data->node=dev->of;
	data->variant=(axp20x_variant)(uintptr_t)dev->of.match->data;
	if((r=i2c_device_init(dev,&data->bus))!=0)return r;
	data->client=data->bus.client;
	mutex_init(&data->lock,"axp20x-i2c");
	if((r=axp20x_read(data,AXP20X_PWR_INPUT_STATUS,&status))!=0)goto fail;
	if((r=axp20x_register_rails(data))!=0)goto fail;
	if((r=mfd_add_devices(dev,axp20x_cells,ARRAY_SIZE(axp20x_cells)))!=0)goto fail;
	dev_info(dev,"AXP%u PMIC registered with %u regulator rails",
		data->variant==AXP20X_VARIANT_209?209U:221U,data->rail_count);
	return 0;
fail:
	cleanup=axp20x_remove(dev);
	if(cleanup)dev->remove_pending=true;
	return cleanup?:r;
}

static of_match axp20x_matches[]={
	{"x-powers,axp209",(void*)(uintptr_t)AXP20X_VARIANT_209},
	{"x-powers,axp221",(void*)(uintptr_t)AXP20X_VARIANT_221},
	{NULL,NULL},
};

static driver axp20x_driver={
	.id="axp20x-i2c",
	.name="AXP20x I2C PMIC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(axp20x_data),
	.probe=axp20x_probe,
	.remove=axp20x_remove,
	.of=axp20x_matches,
};
REGISTER_DRIVER(axp20x_driver);
