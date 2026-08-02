/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"usb-common.h"

uint16_t ktool_usb_u16(const void*value){
	const uint8_t*bytes=value;
	return (uint16_t)bytes[0]|(uint16_t)bytes[1]<<8;
}

void ktool_usb_active_configuration(ktool_usb_device*device,
	const uint8_t**data,size_t*length
){
	struct usbdevfs_ctrltransfer control;
	const struct usb_config_descriptor*config,*fallback=NULL;
	const uint8_t*raw=device->configuration;
	size_t offset=0,fallback_length=0,total;
	uint8_t current=0;
	int got;
	*data=raw,*length=0;
	control=(struct usbdevfs_ctrltransfer){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_CONFIGURATION,.wLength=1,.timeout=1000,
		.data=&current,
	};
	got=ioctl(device->fd,USBDEVFS_CONTROL,&control);
	while(offset+sizeof(*config)<=device->configuration_length){
		config=(const void*)(raw+offset);
		if(config->bDescriptorType!=USB_DT_CONFIG||
		   config->bLength<sizeof(*config))break;
		total=ktool_usb_u16(&config->wTotalLength);
		if(total<config->bLength||total>device->configuration_length-offset)break;
		if(!fallback)fallback=config,fallback_length=total;
		if(got==1&&current&&config->bConfigurationValue==current){
			*data=(const uint8_t*)config,*length=total;
			return;
		}
		offset+=total;
	}
	if(fallback)*data=(const uint8_t*)fallback,*length=fallback_length;
}

int ktool_usb_string(ktool_usb_device*device,uint8_t index,char*out,size_t len){
	struct usbdevfs_ctrltransfer control;
	uint8_t descriptor[255],languages[4];
	uint16_t language=0x0409;
	int got;
	size_t used=0;
	if(!device||device->fd<0||!out||!len){errno=EINVAL;return -1;}
	out[0]=0;
	if(!index){errno=ENOENT;return -1;}
	control=(struct usbdevfs_ctrltransfer){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_DESCRIPTOR,.wValue=(uint16_t)USB_DT_STRING<<8,
		.wLength=sizeof(languages),.timeout=1000,.data=languages,
	};
	got=ioctl(device->fd,USBDEVFS_CONTROL,&control);
	if(got>=4&&languages[1]==USB_DT_STRING)
		language=(uint16_t)languages[2]|(uint16_t)languages[3]<<8;
	control.wValue=(uint16_t)((uint16_t)USB_DT_STRING<<8|index);
	control.wIndex=language,control.wLength=sizeof(descriptor),control.data=descriptor;
	got=ioctl(device->fd,USBDEVFS_CONTROL,&control);
	if(got<2||descriptor[1]!=USB_DT_STRING){if(got>=0)errno=EPROTO;return -1;}
	got=MIN(got,(int)descriptor[0]);
	for(int i=2;i+1<got&&used+1<len;i+=2){
		uint16_t code=(uint16_t)descriptor[i]|(uint16_t)descriptor[i+1]<<8;
		out[used++]=(code>=0x20&&code<0x7f)?(char)code:'?';
	}
	out[used]=0;
	return 0;
}
