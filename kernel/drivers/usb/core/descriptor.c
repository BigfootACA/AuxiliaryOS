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
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/usb/usb.h>
#include"usb-internal.h"

int usb_string(usb_device*udev,uint8_t index,char*out,size_t size){
	uint8_t raw[255];
	size_t actual=0,used=0,length;
	int langid,r;
	if(!udev||!out||!size)return EINVAL;
	out[0]=0;
	if(!index)return ENOENT;
	langid=__atomic_load_n(&udev->string_langid,__ATOMIC_ACQUIRE);
	if(!langid){
		r=usb_get_descriptor(udev,USB_DT_STRING,0,raw,sizeof(raw),&actual);
		if(r&&r!=ENODATA)langid=-1;
		else if(r==ENODATA||(actual>=2U&&raw[1]!=USB_DT_STRING))
			langid=0x0409;
		else{
			actual=actual>=2U?MIN(actual,(size_t)raw[0])&~(size_t)1U:0;
			if(actual<2U)langid=-1;
			else if(actual<4U)langid=0x0409;
			else langid=usb_get_le16(raw+2);
		}
		if(!langid)langid=-1;
		__atomic_store_n(&udev->string_langid,langid,__ATOMIC_RELEASE);
	}
	if(langid<0)return EPIPE;
	r=usb_control_msg(udev,USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		USB_REQ_GET_DESCRIPTOR,(uint16_t)(USB_DT_STRING<<8|index),(uint16_t)langid,
		raw,sizeof(raw),&actual);
	if(r)return r;
	if(actual<2U||raw[0]<2U||raw[1]!=USB_DT_STRING)return ENODATA;
	length=MIN(actual,(size_t)raw[0]);
	for(size_t offset=2;offset+1U<length;offset+=2){
		uint32_t code=usb_get_le16(raw+offset);
		if(!code)break;
		if(code<0x80U){
			if(used+1U>=size)break;
			out[used++]=(char)code;
		}else if(code<0x800U){
			if(used+2U>=size)break;
			out[used++]=(char)(0xc0U|(code>>6));
			out[used++]=(char)(0x80U|(code&0x3fU));
		}else{
			if(used+3U>=size)break;
			out[used++]=(char)(0xe0U|(code>>12));
			out[used++]=(char)(0x80U|((code>>6)&0x3fU));
			out[used++]=(char)(0x80U|(code&0x3fU));
		}
	}
	out[used]=0;
	return 0;
}

void usb_release_bos_descriptor(usb_device*udev){
	if(!udev)return;
	free(udev->bos_blob);
	udev->bos_blob=NULL;
	udev->bos_length=0;
	udev->ssp_cap=NULL;
	udev->ssp_attr_count=0;
}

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

const void*usb_find_extra_descriptor(const usb_host_interface*alt,uint8_t type,unsigned index,size_t*length){
	size_t off;
	if(length)*length=0;
	if(!alt||!alt->raw||alt->raw_length<sizeof(usb_descriptor_header))return NULL;
	off=alt->desc.bLength;
	while(off+sizeof(usb_descriptor_header)<=alt->raw_length){
		const usb_descriptor_header*h=(const void*)(alt->raw+off);
		if(h->bLength<sizeof(*h)||off+h->bLength>alt->raw_length)return NULL;
		if(h->bDescriptorType==type){
			if(!index){
				if(length)*length=h->bLength;
				return h;
			}
			index--;
		}
		off+=h->bLength;
	}
	return NULL;
}

static usb_interface*add_interface(usb_device*udev,uint8_t number){
	usb_interface*interface,*resized;
	if((interface=usb_find_interface(udev,number)))return interface;
	if(udev->num_interfaces>=USB_MAX_INTERFACES){
		SETERR(E2BIG);
		return NULL;
	}
	resized=realloc(udev->interfaces,(udev->num_interfaces+1)*sizeof(*udev->interfaces));
	if(!resized){
		SETERR(ENOMEM);
		return NULL;
	}
	udev->interfaces=resized;
	interface=&udev->interfaces[udev->num_interfaces++];
	memzero(interface,sizeof(*interface));
	interface->udev=udev,interface->number=number;
	return interface;
}

static usb_host_interface*add_altsetting(usb_interface*interface,const usb_interface_descriptor*desc,const uint8_t*raw){
	usb_host_interface*alt,*resized;
	if(usb_find_altsetting(interface,desc->bAlternateSetting)){
		SETERR(EEXIST);
		return NULL;
	}
	if(interface->num_altsettings>=USB_MAX_ALTSETTINGS){
		SETERR(E2BIG);
		return NULL;
	}
	resized=realloc(interface->altsettings,(interface->num_altsettings+1)*sizeof(*interface->altsettings));
	if(!resized){
		SETERR(ENOMEM);
		return NULL;
	}
	interface->altsettings=resized;
	alt=&interface->altsettings[interface->num_altsettings++];
	memzero(alt,sizeof(*alt));
	memcpy(&alt->desc,desc,sizeof(alt->desc));
	alt->raw=raw;
	return alt;
}

static int add_endpoint(usb_host_interface*alt,const usb_endpoint_descriptor*desc){
	usb_endpoint*endpoint,*resized;
	unsigned i;
	uint8_t address=desc->bEndpointAddress&(USB_DIR_IN|USB_ENDPOINT_NUMBER_MASK);
	uint8_t number=address&USB_ENDPOINT_NUMBER_MASK;
	uint16_t raw_packet=usb_get_le16(&desc->wMaxPacketSize);
	uint16_t max_packet=raw_packet&0x7ff;
	if(!number||!max_packet||((raw_packet>>11)&3U)==3U)RET(EINVAL);
	if((desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK)==USB_ENDPOINT_XFER_CONTROL||alt->num_endpoints>=USB_MAX_ENDPOINTS)RET(EINVAL);
	for(i=0;i<alt->num_endpoints;i++)
		if(alt->endpoints[i].desc.bEndpointAddress==address)
			RET(EEXIST);
	resized=realloc(alt->endpoints,(alt->num_endpoints+1)*sizeof(*alt->endpoints));
	if(!resized)RET(ENOMEM);
	alt->endpoints=resized;
	endpoint=&alt->endpoints[alt->num_endpoints++];
	memzero(endpoint,sizeof(*endpoint));
	memcpy(&endpoint->desc,desc,sizeof(endpoint->desc));
	endpoint->desc.bEndpointAddress=address;
	endpoint->max_packet_size=max_packet;
	return 0;
}

static int finish_configuration(usb_device*udev){
	unsigned i,j,k;
	if(!udev->num_interfaces)return EINVAL;
	udev->config.bNumInterfaces=(uint8_t)udev->num_interfaces;
	for(i=0;i<udev->num_interfaces;i++){
		usb_interface*interface=&udev->interfaces[i];
		usb_host_interface*active=usb_find_altsetting(interface,0);
		if(!active)active=&interface->altsettings[0];
		interface->cur_altsetting=active;
		for(j=0;j<interface->num_altsettings;j++){
			usb_host_interface*alt=&interface->altsettings[j];
			alt->desc.bNumEndpoints=(uint8_t)alt->num_endpoints;
			for(k=0;k<alt->num_endpoints;k++){
				usb_endpoint*endpoint=&alt->endpoints[k];
				if(udev->speed>=USB_SPEED_SUPER&&!endpoint->has_ss_companion){
					endpoint->ss_comp.bLength=sizeof(endpoint->ss_comp);
					endpoint->ss_comp.bDescriptorType=USB_DT_SS_ENDPOINT_COMP;
					if(usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_ISOC||usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_INT)
						endpoint->ss_comp.wBytesPerInterval=endpoint->desc.wMaxPacketSize;
					endpoint->has_ss_companion=true;
				}
				endpoint->interface=interface;
			}
		}
	}
	return 0;
}

int usb_parse_configuration(usb_device*udev,const void*data,size_t len){
	const usb_config_descriptor*input=data;
	usb_host_interface*current=NULL;
	usb_endpoint*last_endpoint=NULL;
	uint8_t*blob;
	size_t off,total,current_off=0;
	int r=0;
	if(unlikely(!udev||udev->registered||!data||len<sizeof(*input)))RET(EINVAL);
	if(input->bLength<sizeof(*input)||input->bDescriptorType!=USB_DT_CONFIG)
		RET(EINVAL);
	total=usb_get_le16(&input->wTotalLength);
	if(total<input->bLength||total>len||total>USB_MAX_CONFIG_SIZE||!input->bConfigurationValue||!(input->bmAttributes&USB_CONFIG_ATT_ONE))
		RET(EINVAL);
	if(unlikely(!(blob=malloc(total))))RET(ENOMEM);
	memcpy(blob,data,total);
	usb_release_configuration(udev);
	udev->config_blob=blob,udev->config_length=total;
	memcpy(&udev->config,blob,sizeof(udev->config));
	for(off=udev->config.bLength;off<total;){
		usb_descriptor_header*h;
		if(total-off<sizeof(*h)){
			r=EINVAL;
			goto fail;
		}
		h=(void*)(blob+off);
		if(h->bLength<sizeof(*h)||h->bLength>total-off){
			r=EINVAL;
			goto fail;
		}
		if(h->bDescriptorType==USB_DT_INTERFACE){
			usb_interface_descriptor*desc=(void*)h;
			usb_interface*interface;
			if(h->bLength<sizeof(*desc)||desc->bNumEndpoints>USB_MAX_ENDPOINTS){
				r=EINVAL;
				goto fail;
			}
			if(current)current->raw_length=off-current_off;
			if(!(interface=add_interface(udev,desc->bInterfaceNumber))||!(current=add_altsetting(interface,desc,blob+off))){
				r=errno?:ENOMEM;
				goto fail;
			}
			current_off=off;
			last_endpoint=NULL;
		}else if(h->bDescriptorType==USB_DT_ENDPOINT){
			if(!current||h->bLength<sizeof(usb_endpoint_descriptor)){
				r=EINVAL;
				goto fail;
			}
			if((r=add_endpoint(current,(void*)h))!=0)goto fail;
			last_endpoint=&current->endpoints[current->num_endpoints-1U];
		}else if(h->bDescriptorType==USB_DT_SS_ENDPOINT_COMP){
			usb_ss_endpoint_comp_descriptor*comp=(void*)h;
			if(!last_endpoint||last_endpoint->has_ss_companion||h->bLength<sizeof(*comp)){
				r=EINVAL;
				goto fail;
			}
			memcpy(&last_endpoint->ss_comp,comp,sizeof(*comp));
			if(last_endpoint->ss_comp.bMaxBurst>15)last_endpoint->ss_comp.bMaxBurst=15;
			if(!last_endpoint->extra)last_endpoint->extra=(const uint8_t*)h;
			last_endpoint->extra_length+=h->bLength;
			last_endpoint->has_ss_companion=true;
		}else if(last_endpoint){
			if(!last_endpoint->extra)last_endpoint->extra=(const uint8_t*)h;
			last_endpoint->extra_length+=h->bLength;
		}
		off+=h->bLength;
	}
	if(current)current->raw_length=total-current_off;
	if(off!=total||(r=finish_configuration(udev))!=0)goto fail;
	return 0;
	fail:
	usb_release_configuration(udev);
	return SETERR(r);
}

static int usb_set_interface_common(usb_interface*interface,uint8_t alternate,usb_interface*probe_interface){
	usb_host_interface*alt;
	usb_device*udev;
	int r;
	if(unlikely(!interface||!(udev=interface->udev)))RET(EINVAL);
	r=usb_device_begin_interface_configuration(udev,probe_interface);
	if(unlikely(r!=0))return r;
	if(unlikely(!interface->registered||!udev->configuration_value||!(alt=usb_find_altsetting(interface,alternate)))){
		r=EINVAL;
		goto done;
	}
	r=usb_control_msg(
		udev,USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_INTERFACE,
		USB_REQ_SET_INTERFACE,alternate,interface->number,NULL,0,NULL
	);
	if(!r)interface->cur_altsetting=alt;
	done:
	usb_device_end_configuration(udev);
	return r;
}

int usb_set_interface(usb_interface*interface,uint8_t alternate){
	return usb_set_interface_common(interface,alternate,NULL);
}

int usb_set_interface_in_probe(usb_interface*interface,uint8_t alternate,usb_interface*probe_interface){
	if(unlikely(!probe_interface))RET(EINVAL);
	return usb_set_interface_common(interface,alternate,probe_interface);
}
