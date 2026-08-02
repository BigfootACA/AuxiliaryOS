/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Synchronous USB URB and transfer helpers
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
#include<string.h>
#include<list.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/usb.h>
#include"usb-internal.h"

void usb_init_urb(usb_urb*urb){
	if(urb)memzero(urb,sizeof(*urb));
}

usb_urb*usb_alloc_urb(void){
	usb_urb*urb;
	if(unlikely(!(urb=zalloc(sizeof(*urb)))))EPRET(ENOMEM);
	urb->allocated=true;
	return urb;
}

void usb_free_urb(usb_urb*urb){
	if(urb&&urb->allocated)free(urb);
}

static void reset_filled_urb(usb_urb*urb){
	bool allocated=urb->allocated;
	memzero(urb,sizeof(*urb));
	urb->allocated=allocated;
	urb->timeout_ms=USB_DEFAULT_TIMEOUT_MS;
}

void usb_fill_control_urb(usb_urb*urb,usb_device*udev,
	const usb_ctrlrequest*setup,void*data,size_t len,usb_complete_fn complete,
	void*context
){
	if(!urb)return;
	reset_filled_urb(urb);
	urb->dev=udev,urb->type=USB_TRANSFER_CONTROL;
	urb->transfer_buffer=data,urb->transfer_buffer_length=len;
	urb->complete=complete,urb->context=context;
	if(setup)memcpy(&urb->setup_packet,setup,sizeof(*setup));
}

void usb_fill_bulk_urb(usb_urb*urb,usb_device*udev,uint8_t endpoint,
	void*data,size_t len,usb_complete_fn complete,void*context
){
	if(!urb)return;
	reset_filled_urb(urb);
	urb->dev=udev,urb->type=USB_TRANSFER_BULK,urb->endpoint_address=endpoint;
	urb->transfer_buffer=data,urb->transfer_buffer_length=len;
	urb->complete=complete,urb->context=context;
}

void usb_fill_int_urb(usb_urb*urb,usb_device*udev,uint8_t endpoint,
	void*data,size_t len,unsigned interval,usb_complete_fn complete,void*context
){
	if(!urb)return;
	reset_filled_urb(urb);
	urb->dev=udev,urb->type=USB_TRANSFER_INTERRUPT;
	urb->endpoint_address=endpoint,urb->interval=interval;
	urb->transfer_buffer=data,urb->transfer_buffer_length=len;
	urb->complete=complete,urb->context=context;
}

static int validate_control(usb_urb*urb){
	size_t expected=usb_get_le16(&urb->setup_packet.wLength);
	if(urb->endpoint_address||urb->endpoint)return EINVAL;
	if(expected!=urb->transfer_buffer_length)return EINVAL;
	if(expected&&!urb->transfer_buffer)return EINVAL;
	return 0;
}

static int validate_data_urb(usb_urb*urb){
	usb_endpoint*endpoint;
	uint8_t type;
	if(!(urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK))return EINVAL;
	if(urb->transfer_buffer_length&&!urb->transfer_buffer)return EINVAL;
	if(!(endpoint=usb_find_endpoint(urb->dev,urb->endpoint_address)))return ENOENT;
	if(urb->endpoint&&urb->endpoint!=endpoint)return EINVAL;
	type=usb_endpoint_type(endpoint);
	if(urb->type==USB_TRANSFER_BULK&&type!=USB_ENDPOINT_XFER_BULK)return EINVAL;
	if(urb->type==USB_TRANSFER_INTERRUPT&&type!=USB_ENDPOINT_XFER_INT)return EINVAL;
	if(urb->type==USB_TRANSFER_ISOCHRONOUS)return ENOTSUP;
	urb->endpoint=endpoint;
	if(urb->type==USB_TRANSFER_INTERRUPT&&!urb->interval)
		urb->interval=endpoint->desc.bInterval?:1;
	return 0;
}

static int validate_urb(usb_urb*urb){
	usb_device*udev;
	usb_hcd*hcd;
	if(unlikely(!urb||!(udev=urb->dev)||!udev->bus||
		!(hcd=udev->bus->hcd)||!udev->bus->registered||!hcd->started))return ENODEV;
	if(unlikely(!udev->registered&&!udev->enumerating))return ENODEV;
	if(urb->type==USB_TRANSFER_CONTROL)return validate_control(urb);
	if(urb->type!=USB_TRANSFER_BULK&&urb->type!=USB_TRANSFER_INTERRUPT&&
		urb->type!=USB_TRANSFER_ISOCHRONOUS)return EINVAL;
	if(!udev->registered)return ENODEV;
	return validate_data_urb(urb);
}

int usb_submit_urb(usb_urb*urb){
	usb_hcd*hcd;
	int r;
	if(unlikely((r=validate_urb(urb))!=0))RET(r);
	hcd=urb->dev->bus->hcd;
	urb->actual_length=0,urb->status=0;
	if(unlikely((r=mutex_lock(&hcd->io_lock))!=0))return r;
	r=hcd->ops->submit_urb(hcd,urb);
	if(r<0)r=-r;
	if(!r&&urb->actual_length>urb->transfer_buffer_length){
		urb->actual_length=0,r=EOVERFLOW;
	}
	urb->status=r;
	mutex_unlock(&hcd->io_lock);
	if(urb->complete)urb->complete(urb);
	return r;
}

int usb_control_msg(usb_device*udev,uint8_t request_type,uint8_t request,
	uint16_t value,uint16_t index,void*data,size_t len,size_t*actual
){
	usb_ctrlrequest setup;
	usb_urb urb;
	int r;
	if(actual)*actual=0;
	if(unlikely(len>UINT16_MAX))RET(EMSGSIZE);
	memzero(&setup,sizeof(setup));
	setup.bRequestType=request_type,setup.bRequest=request;
	setup.wValue=usb_cpu_to_le16(value),setup.wIndex=usb_cpu_to_le16(index);
	setup.wLength=usb_cpu_to_le16((uint16_t)len);
	usb_init_urb(&urb);
	usb_fill_control_urb(&urb,udev,&setup,data,len,NULL,NULL);
	r=usb_submit_urb(&urb);
	if(actual)*actual=urb.actual_length;
	return r;
}

int usb_bulk_msg(usb_device*udev,uint8_t endpoint,void*data,size_t len,
	size_t*actual
){
	usb_urb urb;
	int r;
	if(actual)*actual=0;
	usb_init_urb(&urb);
	usb_fill_bulk_urb(&urb,udev,endpoint,data,len,NULL,NULL);
	r=usb_submit_urb(&urb);
	if(actual)*actual=urb.actual_length;
	return r;
}

int usb_interrupt_msg(usb_device*udev,uint8_t endpoint,void*data,
	size_t len,unsigned interval,size_t*actual
){
	usb_urb urb;
	int r;
	if(actual)*actual=0;
	usb_init_urb(&urb);
	usb_fill_int_urb(&urb,udev,endpoint,data,len,interval,NULL,NULL);
	r=usb_submit_urb(&urb);
	if(actual)*actual=urb.actual_length;
	return r;
}

int usb_reset_device(usb_device*udev){
	usb_hcd*hcd;
	int r;
	if(unlikely(!udev||!udev->registered||!udev->bus||
	   !(hcd=udev->bus->hcd)||!udev->bus->registered||!hcd->started))RET(ENODEV);
	if(unlikely(!hcd->ops||!hcd->ops->reset_device))RET(ENOTSUP);
	if(unlikely((r=mutex_lock(&hcd->io_lock))!=0))return r;
	if(unlikely(!udev->registered||!udev->bus->registered||!hcd->started))r=ENODEV;
	else{
		r=hcd->ops->reset_device(hcd,udev);
		if(r<0)r=-r;
	}
	mutex_unlock(&hcd->io_lock);
	return r;
}

int usb_get_descriptor(usb_device*udev,uint8_t type,uint8_t index,
	void*data,size_t len,size_t*actual
){
	return usb_control_msg(udev,USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		USB_REQ_GET_DESCRIPTOR,(uint16_t)((uint16_t)type<<8|index),0,
		data,len,actual);
}

static int usb_find_raw_configuration(usb_device*udev,uint8_t value,
	const uint8_t**data,size_t*length
){
	size_t offset=0,total;
	if(unlikely(!udev||!data||!length))RET(EINVAL);
	while(offset<udev->raw_configurations_length){
		const usb_config_descriptor*config;
		if(udev->raw_configurations_length-offset<sizeof(*config))RET(EPROTO);
		config=(const void*)(udev->raw_configurations+offset);
		total=usb_get_le16(&config->wTotalLength);
		if(config->bLength<sizeof(*config)||config->bDescriptorType!=USB_DT_CONFIG||
		   total<config->bLength||total>udev->raw_configurations_length-offset)
			RET(EPROTO);
		if(config->bConfigurationValue==value){
			*data=(const uint8_t*)config,*length=total;
			return 0;
		}
		offset+=total;
	}
	RET(EINVAL);
}

int usb_set_configuration(usb_device*udev,uint8_t configuration){
	usb_device replacement={0};
	const uint8_t*raw=NULL;
	size_t length=0;
	uint8_t previous;
	int r;
	if(unlikely(!udev||(!udev->enumerating&&!udev->registered)))RET(ENODEV);
	if(configuration&&configuration!=udev->config.bConfigurationValue){
		CHKRET(usb_find_raw_configuration(udev,configuration,&raw,&length));
		CHKRET(usb_parse_configuration(&replacement,raw,length));
	}
	previous=udev->configuration_value;
	r=usb_control_msg(udev,USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		USB_REQ_SET_CONFIGURATION,configuration,0,NULL,0,NULL);
	if(r){
		usb_release_configuration(&replacement);
		return r;
	}
	if(raw&&(r=usb_replace_configuration(udev,&replacement))!=0){
		(void)usb_control_msg(udev,USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
			USB_REQ_SET_CONFIGURATION,previous,0,NULL,0,NULL);
		usb_release_configuration(&replacement);
		return r;
	}
	udev->configuration_value=configuration;
	if(configuration)for(unsigned i=0;i<udev->num_interfaces;i++){
		udev->interfaces[i].cur_altsetting=
			usb_find_altsetting(&udev->interfaces[i],0);
		if(udev->registered)usb_bind_interface(&udev->interfaces[i]);
	}
	return 0;
}

int usb_clear_halt(usb_device*udev,uint8_t endpoint){
	if(unlikely(!udev||!udev->registered||
	   (endpoint&~(USB_DIR_IN|USB_ENDPOINT_NUMBER_MASK))))RET(EINVAL);
	if(unlikely(!udev->configuration_value))RET(ESRCH);
	if(unlikely(!usb_find_endpoint(udev,endpoint)))RET(ENOENT);
	return usb_control_msg(udev,USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_ENDPOINT,
		USB_REQ_CLEAR_FEATURE,USB_ENDPOINT_HALT,endpoint,NULL,0,NULL);
}
