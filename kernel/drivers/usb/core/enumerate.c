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
#include<kernel/core/kernel.h>
#include <kernel/core/boot-trace.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/usb/usb.h>
#include"usb-internal.h"

#define USB_ENUM_TRACE_LIMIT 16U

static unsigned int usb_enum_trace_count;

static void usb_trace_enumeration(usb_device *udev, const char *stage, int error,
				  size_t actual, size_t expected, unsigned int index,
				  const usb_config_descriptor *config)
{
	uintptr_t trace_base;
	size_t trace_size;
	int saved_errno = errno;

	if (error && udev->bus && udev->bus->hcd)
		dev_warn(udev->bus->hcd->dev,
			 "USB %s port %u enumeration failed at %s: %s",
			 udev->parent ? udev->parent->name : "root",
			 udev->port, stage, strerror(error));
	if (!boot_trace_get_range(&trace_base, &trace_size))
		goto out;
	if (__atomic_fetch_add(&usb_enum_trace_count, 1U, __ATOMIC_RELAXED) >=
	    USB_ENUM_TRACE_LIMIT)
		goto out;
	log_debug("USB enum trace bus=%d parent=%u port=%u address=%u speed=%u"
		 " stage=%s error=%d actual=%zu expected=%zu index=%u"
		 " length=%u type=%u ep0=%u configs=%u"
		 " cfg-length=%u cfg-type=%u cfg-total=%u interfaces=%u value=%u",
		 udev->bus->busnum, udev->parent ? udev->parent->address : 0,
		 udev->port, udev->address, udev->speed, stage, error, actual,
		 expected, index, udev->descriptor.bLength,
		 udev->descriptor.bDescriptorType, udev->descriptor.bMaxPacketSize0,
		 udev->descriptor.bNumConfigurations, config ? config->bLength : 0,
		 config ? config->bDescriptorType : 0,
		 config ? usb_get_le16(&config->wTotalLength) : 0,
		 config ? config->bNumInterfaces : 0,
		 config ? config->bConfigurationValue : 0);
out:
	errno = saved_errno;
}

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
	size_t actual = 0;
	int r;
	memzero(&udev->descriptor,sizeof(udev->descriptor));
	r=usb_get_descriptor(udev,USB_DT_DEVICE,0,&udev->descriptor,8,&actual);
	if (r) {
		usb_trace_enumeration(udev, "device-8-transfer", r, actual, 8, 0, NULL);
		return r;
	}
	if (actual != 8 || udev->descriptor.bLength < sizeof(udev->descriptor)) {
		usb_trace_enumeration(udev, "device-8-length", EPROTO, actual, 8, 0, NULL);
		return EPROTO;
	}
	if (udev->descriptor.bDescriptorType != USB_DT_DEVICE ||
	    !valid_ep0_size(udev->speed, udev->descriptor.bMaxPacketSize0)) {
		usb_trace_enumeration(udev, "device-8-fields", EPROTO, actual, 8, 0, NULL);
		return EPROTO;
	}
	actual = 0;
	r=usb_get_descriptor(udev,USB_DT_DEVICE,0,&udev->descriptor,sizeof(udev->descriptor),&actual);
	if (r) {
		usb_trace_enumeration(udev, "device-full-transfer", r, actual,
				      sizeof(udev->descriptor), 0, NULL);
		return r;
	}
	if(
		actual!=sizeof(udev->descriptor)||udev->descriptor.bLength<sizeof(udev->descriptor)||
		udev->descriptor.bDescriptorType!=USB_DT_DEVICE||!udev->descriptor.bNumConfigurations
	){
		usb_trace_enumeration(udev, "device-full-fields", EPROTO, actual,
				      sizeof(udev->descriptor), 0, NULL);
		return EPROTO;
	}
	return 0;
}

static int assign_address(usb_device*udev){
	uint8_t address;
	int r;
	if((r=usb_allocate_address(udev->bus,&address))!=0)return r;
	r=usb_control_msg(udev,USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE,USB_REQ_SET_ADDRESS,address,0,NULL,0,NULL);
	/* USB 2.0 9.2.6.3 requires an address recovery interval before the
	 * device is accessed at its new address. */
	if(!r&&udev->speed<=USB_SPEED_HIGH)msleep(2);
	udev->address=address,udev->address_reserved=true;
	if(!r)snprintf(udev->name,sizeof(udev->name),"usb%d-%u",udev->bus->busnum,udev->port);
	return r;
}

static int fetch_bos_descriptor(usb_device*udev){
	usb_bos_descriptor header;
	usb_bos_descriptor*bos;
	uint8_t*blob;
	size_t actual,total,offset;
	unsigned count;
	int r;
	if(usb_get_le16(&udev->descriptor.bcdUSB)<0x0201)return 0;
	memzero(&header,sizeof(header));
	r=usb_get_descriptor(udev,USB_DT_BOS,0,&header,sizeof(header),&actual);
	if(r||actual!=sizeof(header)||header.bDescriptorType!=USB_DT_BOS||header.bLength<sizeof(header))return 0;
	total=usb_get_le16(&header.wTotalLength);
	if(total<header.bLength||total>USB_MAX_CONFIG_SIZE)return 0;
	if(unlikely(!(blob=malloc(total))))return ENOMEM;
	r=usb_get_descriptor(udev,USB_DT_BOS,0,blob,total,&actual);
	if(r||actual!=total){
		free(blob);
		return 0;
	}
	bos=(void*)blob;
	if(bos->bDescriptorType!=USB_DT_BOS||bos->bLength<sizeof(*bos)||bos->bLength>total){
		free(blob);
		return 0;
	}
	udev->bos_blob=blob;
	udev->bos_length=total;
	offset=bos->bLength;
	for(count=0;count<bos->bNumDeviceCaps;count++){
		usb_dev_cap_header*cap;
		unsigned attributes;
		if(total-offset<sizeof(*cap))break;
		cap=(void*)(blob+offset);
		if(cap->bLength<sizeof(*cap)||cap->bLength>total-offset)break;
		if(
			!udev->ssp_cap&&cap->bDescriptorType==USB_DT_DEVICE_CAPABILITY&&
			cap->bDevCapabilityType==USB_SSP_CAP_TYPE&&cap->bLength>=USB_DT_USB_SSP_CAP_BASE_SIZE
		){
			attributes=usb_get_le32(blob+offset+4);
			udev->ssp_attr_count=(attributes&USB_SSP_SUBLINK_SPEED_ATTRIBS)+1U;
			if(cap->bLength>=USB_DT_USB_SSP_CAP_SIZE(udev->ssp_attr_count-1U))udev->ssp_cap=(void*)cap;
			else udev->ssp_attr_count=0;
		}
		offset+=cap->bLength;
	}
	return 0;
}

static int fetch_configurations(usb_device*udev){
	usb_config_descriptor header;
	uint8_t*raw=NULL,*grown;
	size_t actual = 0, total = 0, length = 0, expected = 0;
	const char *stage = "config-header";
	unsigned int index;
	int r=0;
	for (index = 0; index < udev->descriptor.bNumConfigurations; index++) {
		memzero(&header,sizeof(header));
		stage = "config-header";
		actual = 0;
		expected = sizeof(header);
		r=usb_get_descriptor(udev,USB_DT_CONFIG,(uint8_t)index,&header,sizeof(header),&actual);
		if(r)goto fail;
		if(actual!=sizeof(header)||header.bLength<sizeof(header)||header.bDescriptorType!=USB_DT_CONFIG){
			r=EPROTO;
			goto fail;
		}
		total=usb_get_le16(&header.wTotalLength);
		if(total<sizeof(header)||total>USB_MAX_CONFIG_SIZE||total>SIZE_MAX-length){
			r=EPROTO;
			goto fail;
		}
		grown=realloc(raw,length+total);
		if(unlikely(!grown)){
			r=ENOMEM;
			goto fail;
		}
		raw=grown;
		stage = "config-body";
		actual = 0;
		expected = total;
		r=usb_get_descriptor(udev,USB_DT_CONFIG,(uint8_t)index,raw+length,total,&actual);
		if(r)goto fail;
		if(actual!=total){
			r=EPROTO;
			goto fail;
		}
		stage = "config-parse";
		if(!index&&(r=usb_parse_configuration(udev,raw,total))!=0)goto fail;
		length+=total;
	}
	udev->raw_configurations=raw,udev->raw_configurations_length=length;
	return 0;
	fail:
	usb_trace_enumeration(udev, stage, r, actual, expected, index, &header);
	free(raw);
	return r;
}

int usb_enumerate_device(usb_hcd*hcd,usb_device*parent,unsigned port,usb_speed speed,usb_device**out){
	usb_device*udev=NULL;
	uint8_t configuration;
	int lock_result,r;
	const char *stage = "reset-device";
	bool observed = false;
	if(out)*out=NULL;
	if(unlikely(!hcd||!out||!port))RET(EINVAL);
	if(parent&&unlikely(parent->bus!=&hcd->bus||!usb_device_is_registered(parent)))RET(ENODEV);
	if(unlikely((r=usb_hcd_begin_enumeration(hcd))!=0))return r;
	if(unlikely((r=mutex_lock(&hcd->bus.enum_lock))!=0)){
		usb_hcd_end_enumeration(hcd);
		return r;
	}
	if(unlikely(!(udev=usb_alloc_device(&hcd->bus,parent,port,speed)))){
		r=errno?:ENOMEM;
		goto done;
	}
	if((r=reset_port_device(hcd,udev))!=0)goto fail;
	stage = "device-descriptor";
	if((r=fetch_device_descriptor(udev))!=0)goto fail;
	stage = "set-address";
	if((r=assign_address(udev))!=0)goto fail;
	stage = "bos";
	if((r=fetch_bos_descriptor(udev))!=0)goto fail_reset;
	stage = "configurations";
	if((r=fetch_configurations(udev))!=0)goto fail_reset;
	stage = "choose-configuration";
	if((r=usb_choose_configuration(udev,&configuration))!=0)goto fail_reset;
	stage = "set-configuration";
	if((r=usb_set_configuration(udev,configuration))!=0)
		goto fail_reset;
	/* Interface probes may enumerate a downstream hub recursively. */
	mutex_unlock(&hcd->bus.enum_lock);
	stage = "publish";
	if((r=usb_register_device(udev))!=0){
		usb_trace_enumeration(udev, stage, r, 0, 0, 0, NULL);
		observed = true;
		lock_result=mutex_lock(&hcd->bus.enum_lock);
		if(lock_result){
			usb_free_device(udev);
			usb_hcd_end_enumeration(hcd);
			return SETERR(r);
		}
		goto fail_reset;
	}
	*out=udev;
	usb_hcd_end_enumeration(hcd);
	return 0;
	fail_reset:
	if (!observed)
		usb_trace_enumeration(udev, stage, r, 0, 0, 0, NULL);
	observed = true;
	if(udev->configuration_value)usb_set_configuration(udev,0);
	reset_port_device(hcd,udev);
	fail:
	if (!observed) {
		usb_trace_enumeration(udev, stage, r, 0, 0, 0, NULL);
		dev_debug(hcd->dev, "%s port %u stopped at %s: %s",
			 parent ? parent->name : "root", port, stage,
			 strerror(r));
	}
	usb_free_device(udev);
	done:
	mutex_unlock(&hcd->bus.enum_lock);
	usb_hcd_end_enumeration(hcd);
	return SETERR(r);
}
