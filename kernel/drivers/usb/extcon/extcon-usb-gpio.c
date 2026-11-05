/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* USB ID/VBUS GPIO role source, adapted from Linux extcon-usb-gpio.c. */

#define TAG "extcon-usb-gpio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/usb/usb.h>

typedef struct extcon_usb_gpio{
	device*dev;
	gpio_desc*id;
	gpio_desc*vbus;
	usb_role_switch*role_switch;
}extcon_usb_gpio;

static usb_role extcon_usb_gpio_role(usb_role_switch*sw){
	extcon_usb_gpio*usb=usb_role_switch_get_drvdata(sw);
	int id,vbus;
	if(unlikely(!usb))return USB_ROLE_NONE;
	id=usb->id?gpiod_get_value(usb->id):1;
	vbus=usb->vbus?gpiod_get_value(usb->vbus):id;
	if(id<0||id>1||vbus<0||vbus>1)return USB_ROLE_NONE;
	if(!id)return USB_ROLE_HOST;
	if(vbus)return USB_ROLE_DEVICE;
	return USB_ROLE_NONE;
}

static int extcon_usb_gpio_set(usb_role_switch*sw,usb_role role){
	(void)sw;(void)role;
	return ENOTSUP;
}

static gpio_desc*extcon_usb_gpio_get(device*dev,const char*name){
	gpio_desc*desc;
	int r;
	errno=0;
	if((desc=gpiod_get_optional(dev,name,0))==NULL){
		if(errno&&errno!=ENODEV)return NULL;
		errno=0;
		return NULL;
	}
	if((r=gpiod_request(desc,dev->id))!=0||(r=gpiod_direction_input(desc))!=0){
		gpiod_put(desc);
		errno=r;
		return NULL;
	}
	return desc;
}

static int extcon_usb_gpio_probe(device*dev){
	extcon_usb_gpio*usb;
	usb_role_switch_desc desc;
	int r;
	if(unlikely(!dev||!(usb=dev->data)))return EINVAL;
	memzero(usb,sizeof(*usb));
	usb->dev=dev;
	if(!(usb->id=extcon_usb_gpio_get(dev,"id"))&&errno)return errno;
	if(!(usb->vbus=extcon_usb_gpio_get(dev,"vbus"))&&errno){
		r=errno;
		goto fail;
	}
	if(!usb->id&&!usb->vbus){
		r=ENODEV;
		goto fail;
	}
	desc=(usb_role_switch_desc){
		.name=dev->id,
		.set=extcon_usb_gpio_set,
		.get=extcon_usb_gpio_role,
		.driver_data=usb,
	};
	if(!(usb->role_switch=usb_role_switch_register(dev,&desc))){
		r=errno?:EIO;
		goto fail;
	}
	dev_info(dev,"USB ID/VBUS GPIO role source registered");
	return 0;
fail:
	gpiod_put(usb->vbus);
	usb->vbus=NULL;
	gpiod_put(usb->id);
	usb->id=NULL;
	return r;
}

static int extcon_usb_gpio_remove(device*dev){
	extcon_usb_gpio*usb=dev?dev->data:NULL;
	if(unlikely(!usb))return EINVAL;
	usb_role_switch_unregister(usb->role_switch);
	usb->role_switch=NULL;
	gpiod_put(usb->vbus);
	usb->vbus=NULL;
	gpiod_put(usb->id);
	usb->id=NULL;
	return 0;
}

static of_match extcon_usb_gpio_of_match[]={
	{"linux,extcon-usb-gpio",NULL},
	{NULL,NULL},
};

static driver extcon_usb_gpio_driver={
	.id="extcon-usb-gpio",
	.name="USB GPIO Extcon",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(extcon_usb_gpio),
	.probe=extcon_usb_gpio_probe,
	.remove=extcon_usb_gpio_remove,
	.of=extcon_usb_gpio_of_match,
};

REGISTER_DRIVER(extcon_usb_gpio_driver);
