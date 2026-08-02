/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * USB configuration descriptor parsing and lookup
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

void usb_release_parsed_configuration(usb_device*udev){
	unsigned i,j;
	if(!udev)return;
	for(i=0;i<udev->num_interfaces;i++){
		usb_interface*interface=&udev->interfaces[i];
		for(j=0;j<interface->num_altsettings;j++)
			free(interface->altsettings[j].endpoints);
		free(interface->altsettings);
	}
	free(udev->interfaces);
	free(udev->config_blob);
	udev->interfaces=NULL,udev->num_interfaces=0;
	udev->config_blob=NULL,udev->config_length=0;
	memzero(&udev->config,sizeof(udev->config));
}

void usb_release_configuration(usb_device*udev){
	if(!udev||udev->registered)return;
	usb_release_parsed_configuration(udev);
	free(udev->raw_configurations);
	udev->raw_configurations=NULL,udev->raw_configurations_length=0;
}

usb_interface*usb_find_interface(usb_device*udev,uint8_t number){
	unsigned i;
	if(!udev)return NULL;
	for(i=0;i<udev->num_interfaces;i++)
		if(udev->interfaces[i].number==number)return &udev->interfaces[i];
	return NULL;
}

usb_host_interface*usb_find_altsetting(usb_interface*interface,uint8_t alt){
	unsigned i;
	if(!interface)return NULL;
	for(i=0;i<interface->num_altsettings;i++)
		if(interface->altsettings[i].desc.bAlternateSetting==alt)
			return &interface->altsettings[i];
	return NULL;
}

usb_endpoint*usb_find_endpoint(usb_device*udev,uint8_t address){
	unsigned i,j;
	if(!udev)return NULL;
	for(i=0;i<udev->num_interfaces;i++){
		usb_host_interface*alt=udev->interfaces[i].cur_altsetting;
		if(!alt)continue;
		for(j=0;j<alt->num_endpoints;j++)
			if(alt->endpoints[j].desc.bEndpointAddress==address)
				return &alt->endpoints[j];
	}
	return NULL;
}

const void*usb_find_extra_descriptor(const usb_host_interface*alt,
	uint8_t type,unsigned index,size_t*length
){
	size_t off;
	if(length)*length=0;
	if(!alt||!alt->raw||alt->raw_length<sizeof(usb_descriptor_header))return NULL;
	off=alt->desc.bLength;
	while(off+sizeof(usb_descriptor_header)<=alt->raw_length){
		const usb_descriptor_header*h=(const void*)(alt->raw+off);
		if(h->bLength<sizeof(*h)||off+h->bLength>alt->raw_length)return NULL;
		if(h->bDescriptorType==type){
			if(!index){if(length)*length=h->bLength;return h;}
			index--;
		}
		off+=h->bLength;
	}
	return NULL;
}

static usb_interface*add_interface(usb_device*udev,uint8_t number){
	usb_interface*interface,*resized;
	if((interface=usb_find_interface(udev,number)))return interface;
	if(udev->num_interfaces>=USB_MAX_INTERFACES){SETERR(E2BIG);return NULL;}
	resized=realloc(udev->interfaces,
		(udev->num_interfaces+1)*sizeof(*udev->interfaces));
	if(!resized){SETERR(ENOMEM);return NULL;}
	udev->interfaces=resized;
	interface=&udev->interfaces[udev->num_interfaces++];
	memzero(interface,sizeof(*interface));
	interface->udev=udev,interface->number=number;
	return interface;
}

static usb_host_interface*add_altsetting(usb_interface*interface,
	const usb_interface_descriptor*desc,const uint8_t*raw
){
	usb_host_interface*alt,*resized;
	if(usb_find_altsetting(interface,desc->bAlternateSetting)){
		SETERR(EEXIST);return NULL;
	}
	if(interface->num_altsettings>=USB_MAX_ALTSETTINGS){SETERR(E2BIG);return NULL;}
	resized=realloc(interface->altsettings,
		(interface->num_altsettings+1)*sizeof(*interface->altsettings));
	if(!resized){SETERR(ENOMEM);return NULL;}
	interface->altsettings=resized;
	alt=&interface->altsettings[interface->num_altsettings++];
	memzero(alt,sizeof(*alt));
	memcpy(&alt->desc,desc,sizeof(alt->desc));
	alt->raw=raw;
	return alt;
}

static int add_endpoint(usb_host_interface*alt,
	const usb_endpoint_descriptor*desc
){
	usb_endpoint*endpoint,*resized;
	unsigned i;
	uint8_t number=desc->bEndpointAddress&USB_ENDPOINT_NUMBER_MASK;
	uint16_t max_packet=usb_get_le16(&desc->wMaxPacketSize)&0x7ff;
	if(!number||(desc->bEndpointAddress&0x70)||!max_packet||
		(desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK)==USB_ENDPOINT_XFER_CONTROL||
		alt->num_endpoints>=USB_MAX_ENDPOINTS)RET(EINVAL);
	for(i=0;i<alt->num_endpoints;i++)
		if(alt->endpoints[i].desc.bEndpointAddress==desc->bEndpointAddress)
			RET(EEXIST);
	resized=realloc(alt->endpoints,(alt->num_endpoints+1)*sizeof(*alt->endpoints));
	if(!resized)RET(ENOMEM);
	alt->endpoints=resized;
	endpoint=&alt->endpoints[alt->num_endpoints++];
	memzero(endpoint,sizeof(*endpoint));
	memcpy(&endpoint->desc,desc,sizeof(endpoint->desc));
	endpoint->max_packet_size=max_packet;
	return 0;
}

static int finish_configuration(usb_device*udev){
	unsigned i,j,k;
	if(udev->num_interfaces!=udev->config.bNumInterfaces)return EINVAL;
	for(i=0;i<udev->num_interfaces;i++){
		usb_interface*interface=&udev->interfaces[i];
		usb_host_interface*active=usb_find_altsetting(interface,0);
		if(!active)return EINVAL;
		interface->cur_altsetting=active;
		for(j=0;j<interface->num_altsettings;j++){
			usb_host_interface*alt=&interface->altsettings[j];
			if(alt->num_endpoints!=alt->desc.bNumEndpoints)return EINVAL;
			for(k=0;k<alt->num_endpoints;k++)alt->endpoints[k].interface=interface;
		}
	}
	return 0;
}

int usb_parse_configuration(usb_device*udev,const void*data,size_t len){
	const usb_config_descriptor*input=data;
	usb_host_interface*current=NULL;
	uint8_t*blob;
	size_t off,total,current_off=0;
	int r=0;
	if(unlikely(!udev||udev->registered||!data||len<sizeof(*input)))RET(EINVAL);
	if(input->bLength<sizeof(*input)||input->bDescriptorType!=USB_DT_CONFIG)
		RET(EINVAL);
	total=usb_get_le16(&input->wTotalLength);
	if(total<input->bLength||total>len||total>USB_MAX_CONFIG_SIZE||
		!input->bNumInterfaces||input->bNumInterfaces>USB_MAX_INTERFACES||
		!input->bConfigurationValue||!(input->bmAttributes&USB_CONFIG_ATT_ONE))
		RET(EINVAL);
	if(unlikely(!(blob=malloc(total))))RET(ENOMEM);
	memcpy(blob,data,total);
	usb_release_configuration(udev);
	udev->config_blob=blob,udev->config_length=total;
	memcpy(&udev->config,blob,sizeof(udev->config));
	for(off=udev->config.bLength;off<total;){
		usb_descriptor_header*h;
		if(total-off<sizeof(*h)){r=EINVAL;goto fail;}
		h=(void*)(blob+off);
		if(h->bLength<sizeof(*h)||h->bLength>total-off){r=EINVAL;goto fail;}
		if(h->bDescriptorType==USB_DT_INTERFACE){
			usb_interface_descriptor*desc=(void*)h;
			usb_interface*interface;
			if(h->bLength<sizeof(*desc)||desc->bNumEndpoints>USB_MAX_ENDPOINTS){
				r=EINVAL;goto fail;
			}
			if(current)current->raw_length=off-current_off;
			if(!(interface=add_interface(udev,desc->bInterfaceNumber))||
				!(current=add_altsetting(interface,desc,blob+off))){
				r=errno?:ENOMEM;goto fail;
			}
			current_off=off;
		}else if(h->bDescriptorType==USB_DT_ENDPOINT){
			if(!current||h->bLength<sizeof(usb_endpoint_descriptor)){
				r=EINVAL;goto fail;
			}
			if((r=add_endpoint(current,(void*)h))!=0)goto fail;
		}
		off+=h->bLength;
	}
	if(current)current->raw_length=total-current_off;
	if(off!=total||(r=finish_configuration(udev))!=0)goto fail;
	return 0;
	fail:usb_release_configuration(udev);return SETERR(r);
}

int usb_set_interface(usb_interface*interface,uint8_t alternate){
	usb_host_interface*alt;
	int r;
	if(unlikely(!interface||!interface->registered||
		!(alt=usb_find_altsetting(interface,alternate))))RET(EINVAL);
	r=usb_control_msg(interface->udev,USB_DIR_OUT|USB_TYPE_STANDARD|
		USB_RECIP_INTERFACE,USB_REQ_SET_INTERFACE,alternate,interface->number,
		NULL,0,NULL);
	if(!r)interface->cur_altsetting=alt;
	return r;
}
