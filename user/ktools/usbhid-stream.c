/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"usbhid-dump.h"
#include<limits.h>
#include<time.h>

#define HID_STREAM_SLICE_MS 100U

typedef struct hid_stream{
	unsigned interface;
	unsigned packet;
	unsigned remaining;
	uint8_t endpoint;
	uint8_t*data;
	bool active;
}hid_stream;

typedef struct hid_stream_list{
	hid_stream*items;
	size_t count;
}hid_stream_list;

bool hid_interface_matches(unsigned number,const hid_options*options){
	return !options->have_interface||options->interface==255||
		number==options->interface;
}

void hid_record_header(ktool_usb_device*device,unsigned interface,const char*kind){
	struct timespec now={0};
	(void)clock_gettime(CLOCK_REALTIME,&now);
	printf("%03u:%03u:%03u:%s %lld.%06ld\n",device->busnum,
		device->devnum,interface,kind,(long long)now.tv_sec,
		(long)(now.tv_nsec/1000));
}

void hid_hex(const uint8_t*data,size_t length){
	for(size_t offset=0;offset<length;offset+=16){
		printf("  %04x",(unsigned)offset);
		for(size_t i=0;i<MIN((size_t)16,length-offset);i++)
			printf(" %02x",data[offset+i]);
		putchar('\n');
	}
}

static int hid_driver_ioctl(ktool_usb_device*device,unsigned interface,int action){
	struct usbdevfs_ioctl request={
		.ifno=(int)interface,.ioctl_code=action,.data=NULL,
	};
	return ioctl(device->fd,USBDEVFS_IOCTL,&request);
}

int hid_claim_interface(ktool_usb_device*device,unsigned interface,bool*restore){
	struct usbdevfs_getdriver driver={.interface=interface};
	struct usbdevfs_disconnect_claim claim={.interface=interface};
	int saved;
	if(!device||!restore){errno=EINVAL;return -1;}
	*restore=false;
	if(ioctl(device->fd,USBDEVFS_GETDRIVER,&driver)>=0)*restore=true;
	else if(errno!=ENODATA)return -1;
	if(ioctl(device->fd,USBDEVFS_DISCONNECT_CLAIM,&claim)>=0)return 0;
	saved=errno;
	if(*restore)(void)hid_driver_ioctl(device,interface,USBDEVFS_CONNECT);
	errno=saved;
	return -1;
}

int hid_release_interface(ktool_usb_device*device,unsigned interface,bool restore){
	unsigned number=interface;
	int saved=0,status=0;
	if(ioctl(device->fd,USBDEVFS_RELEASEINTERFACE,&number)<0)
		saved=errno,status=-1;
	if(restore&&hid_driver_ioctl(device,interface,USBDEVFS_CONNECT)<0){
		if(!status)saved=errno;
		status=-1;
	}
	if(status)errno=saved;
	return status;
}

void hid_configuration(ktool_usb_device*device,const uint8_t**data,size_t*length){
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

static int append_stream(hid_stream_list*list,unsigned interface,
	const struct usb_endpoint_descriptor*endpoint,const hid_options*options
){
	hid_stream*grown;
	uint8_t*data;
	unsigned raw=ktool_usb_u16(&endpoint->wMaxPacketSize);
	unsigned transactions=1+MIN((raw>>11)&3U,2U);
	unsigned packet=(raw&0x7ff)*transactions;
	if(!packet)packet=8;
	if(!(data=malloc(packet)))return -1;
	if(!(grown=realloc(list->items,(list->count+1)*sizeof(*grown)))){
		free(data);return -1;
	}
	list->items=grown;
	list->items[list->count++]=(hid_stream){.interface=interface,
		.packet=packet,.remaining=options->timeout,
		.endpoint=endpoint->bEndpointAddress,.data=data};
	return 0;
}

static int collect_streams(ktool_usb_device*device,const hid_options*options,
	hid_stream_list*list
){
	const struct usb_descriptor_header*header;
	const struct usb_interface_descriptor*interface=NULL,*found;
	const struct usb_endpoint_descriptor*endpoint;
	const uint8_t*configuration;
	size_t configuration_length,offset=0;
	hid_configuration(device,&configuration,&configuration_length);
	while(offset+sizeof(*header)<=configuration_length){
		header=(const void*)(configuration+offset);
		if(header->bLength<sizeof(*header)||
		   header->bLength>configuration_length-offset)break;
		if(header->bDescriptorType==USB_DT_INTERFACE&&
		   header->bLength>=sizeof(*interface)){
			found=(const void*)header;
			interface=found->bAlternateSetting==0&&
				found->bInterfaceClass==USB_CLASS_HID&&
				hid_interface_matches(found->bInterfaceNumber,options)?found:NULL;
		}else if(header->bDescriptorType==USB_DT_ENDPOINT&&interface&&
		   header->bLength>=sizeof(*endpoint)){
			endpoint=(const void*)header;
			if((endpoint->bEndpointAddress&USB_DIR_IN)&&
			   (endpoint->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK)==
			   USB_ENDPOINT_XFER_INT&&append_stream(list,
			   interface->bInterfaceNumber,endpoint,options)<0)return -1;
		}
		offset+=header->bLength;
	}
	return 0;
}

static bool interface_active(const hid_stream_list*list,unsigned interface){
	for(size_t i=0;i<list->count;i++)
		if(list->items[i].interface==interface&&list->items[i].active)return true;
	return false;
}

static void release_stream_interface(ktool_usb_device*device,hid_options*options,
	const hid_stream_list*list,bool claimed[UINT8_MAX+1],
	const bool restore[UINT8_MAX+1],unsigned interface
){
	if(!claimed[interface]||interface_active(list,interface))return;
	if(hid_release_interface(device,interface,restore[interface])<0){
		ktool_error("%03u:%03u:%03u: release/reconnect: %s",device->busnum,
			device->devnum,interface,strerror(errno));
		options->failures++;
	}
	claimed[interface]=false;
}

void hid_dump_streams(ktool_usb_device*device,hid_options*options){
	hid_stream_list list={0};
	bool attempted[UINT8_MAX+1]={0},claimed[UINT8_MAX+1]={0};
	bool restore[UINT8_MAX+1]={0};
	size_t active=0;
	if(collect_streams(device,options,&list)<0){
		ktool_perror("HID stream setup"),options->failures++;
		goto out;
	}
	for(size_t i=0;i<list.count;i++){
		hid_stream*stream=&list.items[i];
		unsigned interface=stream->interface;
		if(!attempted[interface]){
			attempted[interface]=true;
			if(hid_claim_interface(device,interface,&restore[interface])<0){
				ktool_error("%03u:%03u:%03u: claim: %s",device->busnum,
					device->devnum,interface,strerror(errno));
				options->failures++;
			}else claimed[interface]=true;
		}
		if(claimed[interface])stream->active=true,active++,options->matches++;
	}
	while(active&&!hid_stop){
		while(hid_paused&&!hid_stop)pause();
		for(size_t i=0;i<list.count&&!hid_stop;i++){
			hid_stream*stream=&list.items[i];
			struct usbdevfs_bulktransfer transfer;
			unsigned slice;
			int got;
			if(!stream->active)continue;
			slice=options->timeout?MIN(stream->remaining,HID_STREAM_SLICE_MS):
				HID_STREAM_SLICE_MS;
			transfer=(struct usbdevfs_bulktransfer){.ep=stream->endpoint,
				.len=stream->packet,.timeout=slice,.data=stream->data};
			got=ioctl(device->fd,USBDEVFS_BULK,&transfer);
			if(got<0&&errno==EINTR)continue;
			if(got<0&&errno==ETIMEDOUT){
				if(options->timeout&&stream->remaining<=slice)
					stream->active=false,active--;
				else if(options->timeout)stream->remaining-=slice;
			}else if(got<0){
				ktool_error("%03u:%03u:%03u: stream: %s",device->busnum,
					device->devnum,stream->interface,strerror(errno));
				options->failures++,stream->active=false,active--;
			}else{
				stream->remaining=options->timeout;
				hid_record_header(device,stream->interface,"STREAM");
				hid_hex(stream->data,(size_t)got),putchar('\n');
				if(options->feedback)ktool_write_all(2,".",1);
			}
			release_stream_interface(device,options,&list,claimed,restore,
				stream->interface);
		}
	}
	for(unsigned i=0;i<=UINT8_MAX;i++){
		for(size_t n=0;n<list.count;n++)
			if(list.items[n].interface==i)list.items[n].active=false;
		release_stream_interface(device,options,&list,claimed,restore,i);
	}
	out:
	for(size_t i=0;i<list.count;i++)free(list.items[i].data);
	free(list.items);
}
