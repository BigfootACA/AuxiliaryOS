/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * In-memory USB host controller self tests
 */

#define TAG "usb-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/usb/usb.h>
#include"usb-selftest-private.h"

const uint8_t test_device_descriptor[]={
	18,USB_DT_DEVICE,0x00,0x02,0,0,0,64,
	0x34,0x12,0x78,0x56,0x00,0x01,1,2,3,2,
};

const uint8_t test_second_config_descriptor[]={
	9,USB_DT_CONFIG,25,0,1,2,0,USB_CONFIG_ATT_ONE,25,
	9,USB_DT_INTERFACE,0,0,1,USB_CLASS_VENDOR_SPEC,0,0,0,
	7,USB_DT_ENDPOINT,0x84,USB_ENDPOINT_XFER_INT,8,0,4,
};

const uint8_t test_config_descriptor[]={
	9,USB_DT_CONFIG,73,0,2,1,0,USB_CONFIG_ATT_ONE,50,
	9,USB_DT_INTERFACE,0,0,2,USB_CLASS_VENDOR_SPEC,0,0,0,
	7,USB_DT_ENDPOINT,0x01,USB_ENDPOINT_XFER_BULK,64,0,0,
	7,USB_DT_ENDPOINT,0x81,USB_ENDPOINT_XFER_BULK,64,0,0,
	9,USB_DT_INTERFACE,1,0,1,USB_CLASS_HID,
	0,0,0,
	9,USB_DT_HID,0x11,0x01,0,1,USB_DT_REPORT,6,0,
	7,USB_DT_ENDPOINT,0x82,USB_ENDPOINT_XFER_INT,8,0,10,
	9,USB_DT_INTERFACE,1,1,1,USB_CLASS_HID,
	0,0,0,
	7,USB_DT_ENDPOINT,0x83,USB_ENDPOINT_XFER_INT,8,0,4,
};

const uint8_t test_report_descriptor[]={
	0x05,0x01,0x09,0x02,0xa1,0x01,
};

size_t passed,failed;
unsigned probes[2],disconnects[2];
bool probe_lifecycle_test;
int probe_unregister_result,probe_device_remove_result;

void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static int test_start(usb_hcd*hcd){
	((usb_test_state*)hcd->data)->starts++;
	return 0;
}

static void test_stop(usb_hcd*hcd){
	((usb_test_state*)hcd->data)->stops++;
}

static int test_reset(usb_hcd*hcd,usb_device*udev){
	usb_test_state*state=hcd->data;
	state->resets++;
	if(!udev->hcd_data){
		if(unlikely(!(udev->hcd_data=malloc(1))))RET(ENOMEM);
		state->device_allocs++;
	}
	if(!udev->registered)state->address=0,state->configuration=0,state->alternate=0;
	return 0;
}

static void test_free_device(usb_hcd*hcd,usb_device*udev){
	usb_test_state*state=hcd->data;
	if(!udev||!udev->hcd_data)return;
	free(udev->hcd_data),udev->hcd_data=NULL;
	state->device_frees++;
}

static int copy_control_data(usb_urb*urb,const void*data,size_t len){
	size_t count=MIN(len,urb->transfer_buffer_length);
	if(count)memcpy(urb->transfer_buffer,data,count);
	urb->actual_length=count;
	return 0;
}

static int test_control(usb_test_state*state,usb_urb*urb){
	usb_ctrlrequest*setup=&urb->setup_packet;
	uint16_t value=usb_get_le16(&setup->wValue);
	state->controls++;
	if(setup->bRequest==USB_REQ_GET_DESCRIPTOR){
		switch(value>>8){
			case USB_DT_DEVICE:return copy_control_data(urb,test_device_descriptor,sizeof(test_device_descriptor));
			case USB_DT_CONFIG:
				if((value&0xff)==0)return copy_control_data(urb,test_config_descriptor,sizeof(test_config_descriptor));
				if((value&0xff)==1)return copy_control_data(urb,test_second_config_descriptor,sizeof(test_second_config_descriptor));
				return EPIPE;
			case USB_DT_REPORT:return copy_control_data(urb,test_report_descriptor,sizeof(test_report_descriptor));
			case USB_DT_STRING:{
				uint8_t raw[64]={0};
				const char*text;
				size_t length;
				if(!(value&0xffU)){
					state->language_requests++;
					if(state->string_error)return state->string_error;
					if(state->empty_language)return copy_control_data(urb,raw,0);
					raw[0]=state->malformed_language?2U:4U;
					raw[1]=USB_DT_STRING;
					raw[2]=(uint8_t)state->string_langid;
					raw[3]=(uint8_t)(state->string_langid>>8);
					return copy_control_data(urb,raw,raw[0]);
				}
				if(!state->string_langid||usb_get_le16(&setup->wIndex)!=state->string_langid)
					return EPIPE;
				switch(value&0xffU){
					case 1:text="Vendor";break;
					case 2:text="Storage";break;
					case 3:text="NONENGLISH";break;
					default:return EPIPE;
				}
				length=strlen(text);
				raw[0]=(uint8_t)(length*2U+2U),raw[1]=USB_DT_STRING;
				for(size_t index=0;index<length;index++)raw[2U+index*2U]=(uint8_t)text[index];
				return copy_control_data(urb,raw,raw[0]);
			}
			default:return EPIPE;
		}
	}
	if(setup->bRequest==USB_REQ_SET_ADDRESS){
		if(urb->dev->address)return EPROTO;
		state->address=(uint8_t)value;
		return 0;
	}
	if(setup->bRequest==USB_REQ_SET_CONFIGURATION){
		if(urb->dev->address!=state->address)return EPROTO;
		state->configuration=(uint8_t)value,state->alternate=0;
		return 0;
	}
	if(
		setup->bRequest==USB_REQ_CLEAR_FEATURE&&(setup->bRequestType&USB_RECIP_MASK)==USB_RECIP_ENDPOINT&&value==USB_ENDPOINT_HALT
	){
		state->clear_halts++;
		return 0;
	}
	if(setup->bRequest==USB_REQ_SET_INTERFACE){
		if(usb_get_le16(&setup->wIndex)!=1||value>1)return EINVAL;
		state->alternate=(uint8_t)value;
		return 0;
	}
	return EPIPE;
}

static int test_submit(usb_hcd*hcd,usb_urb*urb){
	usb_test_state*state=hcd->data;
	size_t count;
	if(state->hold_submit){
		complete(&state->submit_entered);
		while(wait_for_completion(&state->submit_release)==EINTR){}
	}
	if(state->fail_next){
		state->fail_next=false;
		return EIO;
	}
	if(state->next_status){
		int status=state->next_status;
		state->next_status=0;
		return status;
	}
	if(urb->type==USB_TRANSFER_CONTROL)return test_control(state,urb);
	if(!state->configuration)return ENODEV;
	if(urb->type==USB_TRANSFER_BULK){
		state->bulks++;
		if(urb->endpoint_address==0x01){
			if(urb->transfer_buffer_length>sizeof(state->bulk_data))return EMSGSIZE;
			memcpy(state->bulk_data,urb->transfer_buffer,urb->transfer_buffer_length);
			state->bulk_length=urb->actual_length=urb->transfer_buffer_length;
			return 0;
		}
		if(urb->endpoint_address==0x81){
			count=MIN(state->bulk_length,urb->transfer_buffer_length);
			memcpy(urb->transfer_buffer,state->bulk_data,count);
			urb->actual_length=count;
			return 0;
		}
		return EPIPE;
	}
	if(urb->type==USB_TRANSFER_INTERRUPT){
		static const uint8_t report[]={1,2,3};
		state->interrupts++;
		if((state->alternate==0&&urb->endpoint_address!=0x82)||(state->alternate==1&&urb->endpoint_address!=0x83))return EPIPE;
		return copy_control_data(urb,report,sizeof(report));
	}
	if(urb->type==USB_TRANSFER_ISOCHRONOUS){
		state->isochronous++;
		for(unsigned i=0;i<urb->number_of_packets;i++){
			urb->iso_frame_desc[i].actual_length=urb->iso_frame_desc[i].length;
			urb->iso_frame_desc[i].status=0;
		}
		if(state->iso_overflow&&urb->number_of_packets){
			state->iso_overflow=false;
			urb->iso_frame_desc[0].actual_length=urb->iso_frame_desc[0].length+1;
		}
		return 0;
	}
	return ENOTSUP;
}

const usb_hcd_ops test_hcd_ops={
	.start=test_start,
	.stop=test_stop,
	.submit_urb=test_submit,
	.reset_device=test_reset,
	.free_device=test_free_device,
};

static int test_probe(usb_interface*interface,const usb_device_id*id){
	unsigned number=interface->number;
	(void)id;
	if(number>1)return EINVAL;
	if(probe_lifecycle_test){
		probe_lifecycle_test=false;
		probe_unregister_result=usb_unregister_driver(interface->driver);
		probe_device_remove_result=usb_unregister_device(interface->udev);
	}
	probes[number]++;
	usb_set_intfdata(interface,&probes[number]);
	return 0;
}

static void test_disconnect(usb_interface*interface){
	if(interface->number<2)disconnects[interface->number]++;
	usb_set_intfdata(interface,NULL);
}

static const usb_device_id vendor_ids[]={
	{USB_INTERFACE_INFO(USB_CLASS_VENDOR_SPEC,0,0)},
	{},
};

static const usb_device_id hid_ids[]={
	{USB_INTERFACE_INFO(USB_CLASS_HID,0,0)},
	{},
};

usb_driver vendor_driver={
	.name="usb-test-vendor",
	.id_table=vendor_ids,
	.probe=test_probe,
	.disconnect=test_disconnect,
};

usb_driver hid_driver={
	.name="usb-test-hid",
	.id_table=hid_ids,
	.probe=test_probe,
	.disconnect=test_disconnect,
};

void completed(usb_urb*urb){
	bool*called=urb->context;
	*called=true;
}
