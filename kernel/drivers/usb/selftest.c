/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * In-memory USB host controller self tests
 *
 */

#define TAG "usb-test"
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
#include<kernel/log.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/usb.h>
static const uint8_t test_device_descriptor[]={
	18,USB_DT_DEVICE,0x00,0x02,0,0,0,64,
	0x34,0x12,0x78,0x56,0x00,0x01,1,2,3,1,
};
static const uint8_t test_config_descriptor[]={
	9,USB_DT_CONFIG,73,0,2,1,0,USB_CONFIG_ATT_ONE,50,
	9,USB_DT_INTERFACE,0,0,2,USB_CLASS_VENDOR_SPEC,0,0,0,
	7,USB_DT_ENDPOINT,0x01,USB_ENDPOINT_XFER_BULK,64,0,0,
	7,USB_DT_ENDPOINT,0x81,USB_ENDPOINT_XFER_BULK,64,0,0,
	9,USB_DT_INTERFACE,1,0,1,USB_CLASS_HID,
		USB_INTERFACE_SUBCLASS_BOOT,USB_INTERFACE_PROTOCOL_MOUSE,0,
	9,USB_DT_HID,0x11,0x01,0,1,USB_DT_REPORT,6,0,
	7,USB_DT_ENDPOINT,0x82,USB_ENDPOINT_XFER_INT,8,0,10,
	9,USB_DT_INTERFACE,1,1,1,USB_CLASS_HID,
		USB_INTERFACE_SUBCLASS_BOOT,USB_INTERFACE_PROTOCOL_MOUSE,0,
	7,USB_DT_ENDPOINT,0x83,USB_ENDPOINT_XFER_INT,8,0,4,
};
static const uint8_t test_report_descriptor[]={
	0x05,0x01,0x09,0x02,0xa1,0x01,
};
typedef struct usb_test_state{
	usb_hcd hcd;
	uint8_t bulk_data[64];
	size_t bulk_length;
	uint8_t address;
	uint8_t configuration;
	uint8_t alternate;
	bool fail_next;
	unsigned starts;
	unsigned stops;
	unsigned resets;
	unsigned controls;
	unsigned bulks;
	unsigned interrupts;
}usb_test_state;
static size_t passed,failed;
static unsigned probes[2],disconnects[2];
static void check(bool ok,const char*what){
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
	(void)udev;
	state->resets++,state->address=0,state->configuration=0,state->alternate=0;
	return 0;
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
			case USB_DT_DEVICE:return copy_control_data(urb,test_device_descriptor,
				sizeof(test_device_descriptor));
			case USB_DT_CONFIG:return copy_control_data(urb,test_config_descriptor,
				sizeof(test_config_descriptor));
			case USB_DT_REPORT:return copy_control_data(urb,test_report_descriptor,
				sizeof(test_report_descriptor));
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
		state->configuration=(uint8_t)value;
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
	if(state->fail_next){state->fail_next=false;return EIO;}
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
		if((state->alternate==0&&urb->endpoint_address!=0x82)||
			(state->alternate==1&&urb->endpoint_address!=0x83))return EPIPE;
		return copy_control_data(urb,report,sizeof(report));
	}
	return ENOTSUP;
}

static const usb_hcd_ops test_hcd_ops={
	.start=test_start,.stop=test_stop,.submit_urb=test_submit,
	.reset_device=test_reset,
};

static int test_probe(usb_interface*interface,const usb_device_id*id){
	unsigned number=interface->number;
	(void)id;
	if(number>1)return EINVAL;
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
	{USB_INTERFACE_INFO(USB_CLASS_HID,USB_INTERFACE_SUBCLASS_BOOT,
		USB_INTERFACE_PROTOCOL_MOUSE)},
	{},
};
static usb_driver vendor_driver={
	.name="usb-test-vendor",.id_table=vendor_ids,
	.probe=test_probe,.disconnect=test_disconnect,
};
static usb_driver hid_driver={
	.name="usb-test-hid",.id_table=hid_ids,
	.probe=test_probe,.disconnect=test_disconnect,
};

static void completed(usb_urb*urb){
	bool*called=urb->context;
	*called=true;
}

int usb_selftest(void){
	usb_test_state state;
	usb_device*udev=NULL;
	usb_interface*vendor,*hid;
	usb_endpoint*endpoint;
	usb_urb*urb;
	uint8_t tx[]={0x10,0x20,0x30,0x40},rx[8],malformed[sizeof(test_config_descriptor)];
	size_t actual,length;
	bool callback=false;
	int r;
	passed=failed=0;
	memzero(&state,sizeof(state));
	memzero(probes,sizeof(probes)),memzero(disconnects,sizeof(disconnects));
	strlcpy(state.hcd.bus.name,"usb-selftest",sizeof(state.hcd.bus.name));
	state.hcd.bus.busnum=-1,state.hcd.ops=&test_hcd_ops,state.hcd.data=&state;
	log_info("=== USB self test start ===");
	check(usb_register_hcd(&state.hcd)==0&&state.starts==1,
		"register and start a USB host controller");
	if(!state.hcd.bus.registered)goto done;
	check(usb_register_driver(&vendor_driver)==0,
		"register an interface driver before enumeration");
	r=usb_enumerate_device(&state.hcd,NULL,1,USB_SPEED_FULL,&udev);
	check(r==0&&udev&&udev->registered&&state.address==udev->address&&
		state.configuration==1,"enumerate and configure a USB device");
	if(!udev)goto cleanup;
	check(usb_find_device(&state.hcd.bus,udev->address)==udev&&
		usb_get_le16(&udev->descriptor.idVendor)==0x1234&&
		usb_get_le16(&udev->descriptor.idProduct)==0x5678,
		"publish parsed device identity and address");
	vendor=usb_find_interface(udev,0),hid=usb_find_interface(udev,1);
	check(udev->num_interfaces==2&&vendor&&vendor->num_altsettings==1&&
		hid&&hid->num_altsettings==2,"parse interfaces and alternate settings");
	check(vendor&&vendor->driver==&vendor_driver&&probes[0]==1,
		"bind a driver registered before its interface");
	check(hid&&hid->driver==NULL,"leave an unmatched HID interface unbound");
	check(usb_register_driver(&hid_driver)==0&&hid&&
		hid->driver==&hid_driver&&probes[1]==1,
		"bind a driver registered after its interface");
	check(hid&&usb_find_extra_descriptor(hid->cur_altsetting,USB_DT_HID,0,
		&length)&&length==9,"expose HID class descriptors to interface drivers");
	endpoint=usb_find_endpoint(udev,0x82);
	check(endpoint&&usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_INT&&
		usb_endpoint_dir_in(endpoint)&&endpoint->max_packet_size==8,
		"parse endpoint direction, type and packet size");
	check(usb_bulk_msg(udev,0x01,tx,sizeof(tx),&actual)==0&&actual==sizeof(tx),
		"send a bulk OUT transfer");
	memzero(rx,sizeof(rx));
	check(usb_bulk_msg(udev,0x81,rx,sizeof(rx),&actual)==0&&actual==sizeof(tx)&&
		memcmp(rx,tx,sizeof(tx))==0,"receive a short bulk IN transfer");
	memzero(rx,sizeof(rx));
	check(usb_control_msg(udev,USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_INTERFACE,
		USB_REQ_GET_DESCRIPTOR,(uint16_t)USB_DT_REPORT<<8,1,rx,sizeof(rx),
		&actual)==0&&actual==sizeof(test_report_descriptor)&&
		memcmp(rx,test_report_descriptor,actual)==0,
		"fetch a HID report descriptor with a control transfer");
	memzero(rx,sizeof(rx));
	check(usb_interrupt_msg(udev,0x82,rx,sizeof(rx),0,&actual)==0&&actual==3&&
		rx[0]==1&&rx[1]==2&&rx[2]==3,"receive an interrupt IN report");
	check(hid&&usb_set_interface(hid,1)==0&&state.alternate==1&&
		usb_find_endpoint(udev,0x83)&&!usb_find_endpoint(udev,0x82),
		"select and publish an alternate interface setting");
	check(usb_set_interface(hid,0)==0&&state.alternate==0,
		"restore the default interface setting");
	urb=usb_alloc_urb();
	if(urb){
		usb_fill_bulk_urb(urb,udev,0x81,rx,sizeof(rx),completed,&callback);
		r=usb_submit_urb(urb);
		check(r==0&&urb->status==0&&urb->actual_length==sizeof(tx)&&callback,
			"submit and complete an allocated URB");
		usb_free_urb(urb);
	}else check(false,"allocate a USB request block");
	check(usb_bulk_msg(udev,0x82,rx,sizeof(rx),NULL)==EINVAL,
		"reject a transfer helper used with the wrong endpoint type");
	check(usb_interrupt_msg(udev,0x84,rx,sizeof(rx),1,NULL)==ENOENT,
		"reject a transfer to an absent endpoint");
	memcpy(malformed,test_config_descriptor,sizeof(malformed));
	malformed[18]=1;
	check(usb_parse_configuration(&(usb_device){0},malformed,sizeof(malformed))==EINVAL,
		"reject a malformed endpoint descriptor chain");
	state.fail_next=true;
	check(usb_bulk_msg(udev,0x81,rx,sizeof(rx),NULL)==EIO&&
		!mutex_is_locked(&state.hcd.io_lock),
		"release the host lock after an injected transfer error");
	check(usb_unregister_driver(&hid_driver)==0&&hid->driver==NULL&&
		disconnects[1]==1,"disconnect interfaces when a driver is removed");
	check(usb_register_driver(&hid_driver)==0&&hid->driver==&hid_driver&&
		probes[1]==2,"rebind an interface after driver re-registration");
	cleanup:r=usb_unregister_hcd(&state.hcd),udev=NULL;
	check(r==0&&!state.hcd.bus.registered&&state.stops==1&&
		disconnects[0]==1&&disconnects[1]==2,
		"disconnect devices and stop the host controller");
	if(vendor_driver.registered)check(usb_unregister_driver(&vendor_driver)==0,
		"unregister the vendor interface driver");
	if(hid_driver.registered)check(usb_unregister_driver(&hid_driver)==0,
		"unregister the HID interface driver");
	done:if(state.hcd.bus.registered)usb_unregister_hcd(&state.hcd);
	if(vendor_driver.registered)usb_unregister_driver(&vendor_driver);
	if(hid_driver.registered)usb_unregister_driver(&hid_driver);
	log_info("=== USB self test done: %"FMT_S" passed, %"FMT_S" failed ===",
		passed,failed);
	return failed?EIO:0;
}
