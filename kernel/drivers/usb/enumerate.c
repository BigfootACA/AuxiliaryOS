/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * USB device enumeration
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/usb.h>
#include"usb-internal.h"

static bool valid_ep0_size(usb_speed speed,uint8_t size){
	if(speed==USB_SPEED_LOW)return size==8;
	if(speed==USB_SPEED_FULL)return size==8||size==16||size==32||size==64;
	if(speed==USB_SPEED_HIGH)return size==64;
	if(speed==USB_SPEED_SUPER||speed==USB_SPEED_SUPER_PLUS)return size==9;
	return false;
}

static int reset_port_device(usb_hcd*hcd,usb_device*udev){
	int r;
	if(!hcd->ops->reset_device)return 0;
	if((r=mutex_lock(&hcd->io_lock))!=0)return r;
	r=hcd->ops->reset_device(hcd,udev);
	if(r<0)r=-r;
	mutex_unlock(&hcd->io_lock);
	return r;
}

static int fetch_device_descriptor(usb_device*udev){
	size_t actual;
	int r;
	memzero(&udev->descriptor,sizeof(udev->descriptor));
	r=usb_get_descriptor(udev,USB_DT_DEVICE,0,&udev->descriptor,8,&actual);
	if(r)return r;
	if(actual!=8||udev->descriptor.bLength<sizeof(udev->descriptor)||
		udev->descriptor.bDescriptorType!=USB_DT_DEVICE||
		!valid_ep0_size(udev->speed,udev->descriptor.bMaxPacketSize0))return EPROTO;
	r=usb_get_descriptor(udev,USB_DT_DEVICE,0,&udev->descriptor,
		sizeof(udev->descriptor),&actual);
	if(r)return r;
	if(actual!=sizeof(udev->descriptor)||
		udev->descriptor.bLength<sizeof(udev->descriptor)||
		udev->descriptor.bDescriptorType!=USB_DT_DEVICE||
		!udev->descriptor.bNumConfigurations)return EPROTO;
	return 0;
}

static int assign_address(usb_device*udev){
	uint8_t address;
	int r;
	if((r=usb_allocate_address(udev->bus,&address))!=0)return r;
	r=usb_control_msg(udev,USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		USB_REQ_SET_ADDRESS,address,0,NULL,0,NULL);
	udev->address=address,udev->address_reserved=true;
	if(!r)snprintf(udev->name,sizeof(udev->name),"usb%d-%u",
		udev->bus->busnum,udev->port);
	return r;
}

static int fetch_configurations(usb_device*udev){
	usb_config_descriptor header;
	uint8_t*raw=NULL,*grown;
	size_t actual,total,length=0;
	int r=0;
	for(unsigned index=0;index<udev->descriptor.bNumConfigurations;index++){
		memzero(&header,sizeof(header));
		r=usb_get_descriptor(udev,USB_DT_CONFIG,(uint8_t)index,&header,
			sizeof(header),&actual);
		if(r)goto fail;
		if(actual!=sizeof(header)||header.bLength<sizeof(header)||
		   header.bDescriptorType!=USB_DT_CONFIG){r=EPROTO;goto fail;}
		total=usb_get_le16(&header.wTotalLength);
		if(total<sizeof(header)||total>USB_MAX_CONFIG_SIZE||
		   total>SIZE_MAX-length){r=EPROTO;goto fail;}
		if(unlikely(!(grown=realloc(raw,length+total)))){r=ENOMEM;goto fail;}
		raw=grown;
		r=usb_get_descriptor(udev,USB_DT_CONFIG,(uint8_t)index,raw+length,
			total,&actual);
		if(r)goto fail;
		if(actual!=total){r=EPROTO;goto fail;}
		if(!index&&(r=usb_parse_configuration(udev,raw,total))!=0)goto fail;
		length+=total;
	}
	udev->raw_configurations=raw,udev->raw_configurations_length=length;
	return 0;
	fail:free(raw);return r;
}

int usb_enumerate_device(usb_hcd*hcd,usb_device*parent,unsigned port,
	usb_speed speed,usb_device**out
){
	usb_device*udev=NULL;
	int r;
	if(out)*out=NULL;
	if(unlikely(!hcd||!out||!hcd->bus.registered||!port||
		(parent&&(!parent->registered||parent->bus!=&hcd->bus))))RET(EINVAL);
	if(unlikely((r=mutex_lock(&hcd->bus.enum_lock))!=0))return r;
	if(unlikely(!(udev=usb_alloc_device(&hcd->bus,parent,port,speed)))){
		r=errno?:ENOMEM;goto done;
	}
	if((r=reset_port_device(hcd,udev))!=0)goto fail;
	if((r=fetch_device_descriptor(udev))!=0)goto fail;
	if((r=assign_address(udev))!=0)goto fail;
	if((r=fetch_configurations(udev))!=0)goto fail_reset;
	if((r=usb_set_configuration(udev,udev->config.bConfigurationValue))!=0)
		goto fail_reset;
	if((r=usb_register_device(udev))!=0)goto fail_reset;
	*out=udev;
	mutex_unlock(&hcd->bus.enum_lock);
	return 0;
	fail_reset:
	if(udev->configuration_value)usb_set_configuration(udev,0);
	reset_port_device(hcd,udev);
	fail:usb_free_device(udev);
	done:mutex_unlock(&hcd->bus.enum_lock);return SETERR(r);
}
