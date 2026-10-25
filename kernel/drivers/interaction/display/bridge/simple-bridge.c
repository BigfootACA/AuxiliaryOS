// SPDX-License-Identifier: GPL-2.0-or-later
/* Transparent non-programmable display bridge power sequencing. */

#define TAG "simple-display-bridge"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/power/regulator.h>

typedef struct simple_bridge{
	device*dev;
	regulator*vdd;
	gpio_desc*enable;
	bool enable_requested;
	bool powered;
}simple_bridge;

static void simple_bridge_put(simple_bridge*bridge){
	if(bridge->enable){
		if(bridge->enable_requested)gpiod_free(bridge->enable);
		gpiod_put(bridge->enable);
		bridge->enable=NULL;
		bridge->enable_requested=false;
	}
	if(bridge->vdd){
		regulator_put(bridge->vdd);
		bridge->vdd=NULL;
	}
}

static int simple_bridge_probe(device*dev){
	simple_bridge*bridge;
	int r;
	if(unlikely(!dev||!(bridge=dev->data)))return EINVAL;
	bridge->dev=dev;
	if((r=pinctrl_apply_default(dev))!=0)return r;
	errno=0;
	bridge->vdd=regulator_get_optional(dev,"vdd");
	if(!bridge->vdd&&errno&&errno!=ENODEV&&errno!=ENOENT)return errno;
	errno=0;
	bridge->enable=gpiod_get_optional(dev,"enable",0);
	if(!bridge->enable&&errno&&errno!=ENODEV&&errno!=ENOENT){
		r=errno;
		goto fail;
	}
	if(bridge->enable){
		if((r=gpiod_request(bridge->enable,"simple-display-bridge"))!=0)
			goto fail;
		bridge->enable_requested=true;
		if((r=gpiod_direction_output(bridge->enable,false))!=0)goto fail;
	}
	if(bridge->vdd&&(r=regulator_enable(bridge->vdd))!=0)goto fail;
	if(bridge->enable&&(r=gpiod_set_value(bridge->enable,true))!=0){
		if(bridge->vdd)(void)regulator_disable(bridge->vdd);
		goto fail;
	}
	bridge->powered=true;
	dev_info(dev,"transparent display bridge powered");
	return 0;
fail:
	if(bridge->enable)(void)gpiod_set_value(bridge->enable,false);
	simple_bridge_put(bridge);
	return r;
}

static int simple_bridge_remove(device*dev){
	simple_bridge*bridge=dev?dev->data:NULL;
	int first=0,r;
	if(unlikely(!bridge))return EINVAL;
	if(bridge->powered&&bridge->enable&&(r=gpiod_set_value(bridge->enable,false))!=0)first=r;
	if(bridge->powered&&bridge->vdd&&(r=regulator_disable(bridge->vdd))!=0&&!first)first=r;
	if(first)return first;
	bridge->powered=false;
	simple_bridge_put(bridge);
	return 0;
}

/* Keep this list aligned with Linux drivers/gpu/drm/bridge/simple-bridge.c. */
static const of_match simple_bridge_of_match[]={
	{"dumb-vga-dac",NULL},
	{"adi,adv7123",NULL},
	{"algoltek,ag6311",NULL},
	{"asl-tek,cs5263",NULL},
	{"chrontel,ch7218a",NULL},
	{"parade,ps185hdm",NULL},
	{"radxa,ra620",NULL},
	{"realtek,rtd2171",NULL},
	{"ti,opa362",NULL},
	{"ti,ths8135",NULL},
	{"ti,ths8134",NULL},
	{NULL,NULL},
};

static driver simple_bridge_driver={
	.id="simple-display-bridge",
	.name="Transparent non-programmable display bridge",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(simple_bridge),
	.probe=simple_bridge_probe,
	.remove=simple_bridge_remove,
	.of=(of_match*)simple_bridge_of_match,
};

REGISTER_DRIVER(simple_bridge_driver);
