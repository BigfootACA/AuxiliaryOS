/* SPDX-License-Identifier: GPL-2.0-or-later */
/* USB HID transport adapted from Linux drivers/hid/usbhid/hid-core.c. */

#define TAG "usbhid"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/video/kiosk-guard.h>
#include<kernel/usb/usb.h>
#include"hid.h"

typedef struct hid_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t bcdHID;
	uint8_t bCountryCode;
	uint8_t bNumDescriptors;
	uint8_t bReportDescriptorType;
	uint16_t wReportDescriptorLength;
}__attribute__((packed))hid_descriptor;

static size_t usbhid_report_length(hid_report*report){
	return report?(report->size+7U)/8U:0;
}

int usbhid_get_report_descriptor(hid_device*hid){
	usb_host_interface*alt;
	hid_descriptor*descriptor;
	size_t descriptor_length,actual=0;
	uint8_t*buffer;
	int r;
	if(unlikely(!hid||!hid->interface||!(alt=hid->interface->cur_altsetting)))return EINVAL;
	descriptor= (hid_descriptor*)usb_find_extra_descriptor(alt,USB_DT_HID,0,&descriptor_length);
	if(!descriptor||descriptor_length<sizeof(*descriptor)||descriptor->bNumDescriptors==0)return ENOENT;
	if(descriptor->bReportDescriptorType!=USB_DT_REPORT)return ENOTSUP;
	descriptor_length=usb_get_le16(&descriptor->wReportDescriptorLength);
	if(!descriptor_length)return EINVAL;
	if(descriptor_length>HID_MAX_DESCRIPTOR_SIZE)return E2BIG;
	if(!(buffer=malloc(descriptor_length)))return ENOMEM;
	(void)usb_control_msg(
		hid->interface->udev,USB_DIR_OUT|USB_TYPE_CLASS|USB_RECIP_INTERFACE,
		HID_REQ_SET_IDLE,0,hid->interface->number,NULL,0,NULL
	);
	for(unsigned retry=0;retry<4U;retry++){
		memzero(buffer,descriptor_length),actual=0;
		r=usb_control_msg(
			hid->interface->udev,USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_INTERFACE,
			USB_REQ_GET_DESCRIPTOR,(uint16_t)USB_DT_REPORT<<8,hid->interface->number,
			buffer,descriptor_length,&actual
		);
		if(r||actual==descriptor_length)break;
	}
	if(r||actual!=descriptor_length){
		free(buffer);
		return r?:EIO;
	}
	r=hid_parse_report(hid,buffer,actual);
	free(buffer);
	return r;
}

static usb_endpoint*usbhid_input_endpoint(hid_device*hid){
	usb_host_interface*alt=hid&&hid->interface?hid->interface->cur_altsetting:NULL;
	if(!alt)return NULL;
	for(unsigned i=0;i<alt->num_endpoints;i++){
		usb_endpoint*endpoint=&alt->endpoints[i];
		if(usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_INT&&usb_endpoint_dir_in(endpoint))return endpoint;
	}
	return NULL;
}

static unsigned usbhid_input_buffer_length(hid_device*hid){
	unsigned length=0;
	if(!hid)return 0;
	for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++){
		hid_report*report=hid->reports[HID_INPUT_REPORT][id];
		if(report)length=MAX(length,(unsigned)usbhid_report_length(report)+(hid->numbered[HID_INPUT_REPORT]?1U:0U));
	}
	return length;
}

static int usbhid_worker(void*argument){
	hid_device*hid=argument;
	while(!__atomic_load_n(&hid->stopping,__ATOMIC_ACQUIRE)){
		sched_handoff_checkpoint();
		usb_urb urb;
		int r;
		memzero(hid->input_buffer,hid->input_buffer_length);
		usb_init_urb(&urb);
		usb_fill_int_urb(
			&urb,hid->interface->udev,hid->input_endpoint->desc.bEndpointAddress,
			hid->input_buffer,hid->input_buffer_length,hid->input_endpoint->desc.bInterval,NULL,NULL
		);
		urb.timeout_ms=HID_POLL_TIMEOUT_MS;
		r=usb_submit_urb(&urb);
		if(__atomic_load_n(&hid->stopping,__ATOMIC_ACQUIRE))break;
		if(!r&&urb.actual_length){
			if(kiosk_guard_input_check(false))continue;
			hidraw_report_event(hid,hid->input_buffer,urb.actual_length);
			(void)hidinput_report(hid,hid->input_buffer,urb.actual_length);
		}
		else if(r==ETIMEDOUT||r==EAGAIN)continue;
		else if(r==EPIPE){
			(void)usb_clear_halt(hid->interface->udev,hid->input_endpoint->desc.bEndpointAddress);
			task_msleep(10U);
		}else if(r==ENODEV||r==ECANCELED||r==ESHUTDOWN)break;
		else if(r)task_msleep(10U);
	}
	return 0;
}

int usbhid_start(hid_device*hid){
	int r;
	if(unlikely(!hid||!(hid->input_endpoint=usbhid_input_endpoint(hid))))return ENODEV;
	hid->input_buffer_length=usbhid_input_buffer_length(hid);
	if(!hid->input_buffer_length)return ENODEV;
	if(!(hid->input_buffer=zalloc(hid->input_buffer_length)))return ENOMEM;
	hid->worker=task_create_kernel_ex("usbhid",usbhid_worker,hid,TASK_PRIORITY_DEFAULT,false);
	if(!hid->worker){
		free(hid->input_buffer),hid->input_buffer=NULL;
		return errno?:ENOMEM;
	}
	if((r=task_start(hid->worker))!=0){
		task_free(hid->worker),hid->worker=NULL;
		free(hid->input_buffer),hid->input_buffer=NULL;
		return r;
	}
	hid->worker_started=true;
	return 0;
}

int usbhid_stop(hid_device*hid){
	int r;
	if(!hid||!hid->worker)return 0;
	__atomic_store_n(&hid->stopping,true,__ATOMIC_RELEASE);
	(void)task_wake(hid->worker);
	do{
		r=task_join(hid->worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	hid->worker=NULL, hid->worker_started=false;
	return 0;
}

static void usbhid_put_bits(uint8_t*data,unsigned offset,unsigned size,uint32_t value){
	for(unsigned bit=0;bit<size;bit++){
		uint8_t mask=BIT((offset+bit)%8U);
		if(value&BIT(bit))data[(offset+bit)/8U]|=mask;
		else data[(offset+bit)/8U]&=~mask;
	}
}

int hid_set_output(hid_device*hid,hid_report*report){
	uint8_t*buffer;
	size_t length;
	int r;
	if(unlikely(!hid||!report))return EINVAL;
	length=usbhid_report_length(report)+(hid->numbered[HID_OUTPUT_REPORT]?1U:0U);
	if(!length)return EINVAL;
	if(!(buffer=zalloc(length)))return ENOMEM;
	if(hid->numbered[HID_OUTPUT_REPORT])buffer[0]=report->id;
	for(unsigned fi=0;fi<report->field_count;fi++){
		hid_field*field=report->fields[fi];
		for(unsigned i=0;i<field->report_count;i++)
			usbhid_put_bits(buffer+(hid->numbered[HID_OUTPUT_REPORT]?1U:0U),
				field->report_offset+i*field->report_size,field->report_size,(uint32_t)field->value[i]);
	}
	if(hid->ll_driver){
		size_t actual=0;
		if(!hid->numbered[HID_OUTPUT_REPORT]){
			uint8_t*numbered=malloc(length+1);
			if(!numbered){free(buffer);return ENOMEM;}
			numbered[0]=0;memcpy(numbered+1,buffer,length);
			r=hid_raw_request(hid,report->id,numbered,length+1,HID_OUTPUT_REPORT,false,&actual);
			free(numbered);
		}else r=hid_raw_request(hid,report->id,buffer,length,HID_OUTPUT_REPORT,false,&actual);
	}else r=usb_control_msg(
		hid->interface->udev,USB_DIR_OUT|USB_TYPE_CLASS|USB_RECIP_INTERFACE,
		HID_REQ_SET_REPORT,(uint16_t)HID_REPORT_TYPE_OUTPUT<<8|report->id,
		hid->interface->number,buffer,length,NULL
	);
	free(buffer);
	return r;
}

int usbhid_set_output(hid_device*hid,hid_report*report){return hid_set_output(hid,report);}

int usbhid_raw_request(
	hid_device*hid,unsigned report_number,uint8_t*buffer,size_t length,
	unsigned report_type,bool get,size_t*actual
){
	uint8_t*payload=buffer;
	size_t payload_length=length;
	size_t transferred=0;
	bool skipped=false;
	int r;
	if(actual)*actual=0;
	if(unlikely(!hid||!buffer||!length||!actual||report_number>=HID_MAX_REPORT_IDS))return EINVAL;
	buffer[0]=(uint8_t)report_number;
	if(!report_number){
		if(length<2U)return EINVAL;
		payload++,payload_length--,skipped=true;
	}
	r=usb_control_msg(
		hid->interface->udev,
		(get?USB_DIR_IN:USB_DIR_OUT)|USB_TYPE_CLASS|USB_RECIP_INTERFACE,
		get?HID_REQ_GET_REPORT:HID_REQ_SET_REPORT,
		(uint16_t)((report_type+1U)<<8|report_number),hid->interface->number,
		payload,payload_length,&transferred
	);
	if(r)return r;
	*actual=transferred+(skipped?1U:0U);
	return 0;
}

void usbhid_release(hid_device*hid){
	if(!hid)return;
	free(hid->input_buffer),hid->input_buffer=NULL,hid->input_buffer_length=0;
	hid_release_reports(hid);
}
