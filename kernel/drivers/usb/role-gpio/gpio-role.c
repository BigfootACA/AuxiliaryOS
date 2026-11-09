/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* USB ID/VBUS role provider for the Linux extcon-usb-gpio binding. */

#define TAG "usb-gpio-role"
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
#include"gpio-role.h"

typedef struct usb_gpio_role{
	device*dev;
	gpio_desc*id;
	gpio_desc*vbus;
	usb_role_switch*role_switch;
}usb_gpio_role;

static usb_role usb_gpio_role_get(usb_role_switch*sw){
	usb_gpio_role*usb=usb_role_switch_get_drvdata(sw);
	int id,vbus;
	if(unlikely(!usb))return USB_ROLE_NONE;
	id=usb->id?gpiod_get_value(usb->id):1;
	vbus=usb->vbus?gpiod_get_value(usb->vbus):0;
	return usb_gpio_role_resolve_role(usb->id!=NULL,id,
		usb->vbus!=NULL,vbus);
}

static int usb_gpio_role_set(usb_role_switch*sw,usb_role role){
	(void)sw;(void)role;
	return ENOTSUP;
}

static gpio_desc*usb_gpio_role_get_gpio(device*dev,const char*name){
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

static int usb_gpio_role_probe(device*dev){
	usb_gpio_role*usb;
	usb_role_switch_desc desc;
	int r;
	if(unlikely(!dev||!(usb=dev->data)))return EINVAL;
	memzero(usb,sizeof(*usb));
	usb->dev=dev;
	if(!(usb->id=usb_gpio_role_get_gpio(dev,"id"))&&errno)return errno;
	if(!(usb->vbus=usb_gpio_role_get_gpio(dev,"vbus"))&&errno){
		r=errno;
		goto fail;
	}
	if(!usb->id&&!usb->vbus){
		r=ENODEV;
		goto fail;
	}
	desc=(usb_role_switch_desc){
		.name=dev->id,
		.set=usb_gpio_role_set,
		.get=usb_gpio_role_get,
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

static int usb_gpio_role_remove(device*dev){
	usb_gpio_role*usb=dev?dev->data:NULL;
	if(unlikely(!usb))return EINVAL;
	usb_role_switch_unregister(usb->role_switch);
	usb->role_switch=NULL;
	gpiod_put(usb->vbus);
	usb->vbus=NULL;
	gpiod_put(usb->id);
	usb->id=NULL;
	return 0;
}

static of_match usb_gpio_role_of_match[]={
	{"linux,extcon-usb-gpio",NULL},
	{NULL,NULL},
};

static driver usb_gpio_role_driver={
	.id="usb-gpio-role",
	.name="USB GPIO role source",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(usb_gpio_role),
	.probe=usb_gpio_role_probe,
	.remove=usb_gpio_role_remove,
	.of=usb_gpio_role_of_match,
};

REGISTER_DRIVER(usb_gpio_role_driver);
