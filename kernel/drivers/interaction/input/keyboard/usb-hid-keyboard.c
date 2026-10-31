/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * USB HID boot-protocol keyboard, based on Linux usbkbd.
 */

#define TAG "usb-hid-keyboard"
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
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/usb/usb.h>
#include<kernel/interaction/input/input.h>

#define HID_REQ_SET_REPORT   0x09U
#define HID_REQ_SET_IDLE     0x0aU
#define HID_REQ_SET_PROTOCOL 0x0bU
#define HID_OUTPUT_REPORT    0x02U
#define HID_BOOT_PROTOCOL    0U
#define HID_POLL_TIMEOUT_MS  100U
#define HID_KEYBOARD_REPORT_SIZE 8U

typedef struct usb_hid_keyboard{
	usb_interface*interface;
	usb_endpoint*endpoint;
	input_dev input;
	task*worker;
	char name[64];
	char phys[64];
	uint8_t report[HID_KEYBOARD_REPORT_SIZE];
	uint8_t previous[HID_KEYBOARD_REPORT_SIZE];
	uint8_t leds;
	bool stopping;
	bool worker_started;
	bool input_registered;
}usb_hid_keyboard;

/* Linux HID keyboard-page translation, including the eight modifiers. */
static const uint8_t usb_hid_keyboard_map[256]={
	0,0,0,0,30,48,46,32,18,33,34,35,23,36,37,38,
	50,49,24,25,16,19,31,20,22,47,17,45,21,44,2,3,
	4,5,6,7,8,9,10,11,28,1,14,15,57,12,13,26,
	27,43,43,39,40,41,51,52,53,58,59,60,61,62,63,64,
	65,66,67,68,87,88,99,70,119,110,102,104,111,107,109,106,
	105,108,103,69,98,55,74,78,96,79,80,81,75,76,77,71,
	72,73,82,83,86,127,116,117,183,184,185,186,187,188,189,190,
	191,192,193,194,134,138,130,132,128,129,131,137,133,135,136,113,
	115,114,0,0,0,121,0,89,93,124,92,94,95,0,0,0,
	122,123,90,91,85,0,0,0,0,0,0,0,0,0,0,0,
	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
	29,42,56,125,97,54,100,126,164,166,165,163,161,115,114,113,
	150,158,159,128,136,177,178,176,142,152,173,140,0,0,0,0,
};

static bool usb_hid_keyboard_contains(const uint8_t*keys,uint8_t usage){
	for(unsigned i=0;i<6U;i++)if(keys[i]==usage)return true;
	return false;
}

static void usb_hid_keyboard_report(usb_hid_keyboard*keyboard){
	uint8_t*current=keyboard->report;
	uint8_t*previous=keyboard->previous;
	bool rollover=false;
	for(unsigned i=2U;i<HID_KEYBOARD_REPORT_SIZE;i++)
		if(current[i]>=1U&&current[i]<=3U)rollover=true;
	for(unsigned i=0;i<8U;i++)if((current[0]^previous[0])&BIT(i)){
		uint8_t code=usb_hid_keyboard_map[0xe0U+i];
		if(code)input_report_key(&keyboard->input,code,!!(current[0]&BIT(i)));
	}
	if(!rollover){
		for(unsigned i=2U;i<HID_KEYBOARD_REPORT_SIZE;i++){
			uint8_t usage=previous[i];
			uint8_t code=usb_hid_keyboard_map[usage];
			if(usage>3U&&!usb_hid_keyboard_contains(current+2U,usage)){
				input_report_msc(&keyboard->input,MSC_SCAN,usage);
				input_report_key(&keyboard->input,code?:KEY_UNKNOWN,false);
			}
		}
		for(unsigned i=2U;i<HID_KEYBOARD_REPORT_SIZE;i++){
			uint8_t usage=current[i];
			uint8_t code=usb_hid_keyboard_map[usage];
			if(usage>3U&&!usb_hid_keyboard_contains(previous+2U,usage)){
				input_report_msc(&keyboard->input,MSC_SCAN,usage);
				input_report_key(&keyboard->input,code?:KEY_UNKNOWN,true);
			}
		}
		memcpy(previous+2U,current+2U,6U);
	}
	previous[0]=current[0];
	input_sync(&keyboard->input);
}

static void usb_hid_keyboard_release_keys(usb_hid_keyboard*keyboard){
	for(unsigned i=0;i<8U;i++)if(keyboard->previous[0]&BIT(i))
		input_report_key(&keyboard->input,usb_hid_keyboard_map[0xe0U+i],false);
	for(unsigned i=2U;i<HID_KEYBOARD_REPORT_SIZE;i++)if(keyboard->previous[i])
		input_report_key(&keyboard->input,usb_hid_keyboard_map[keyboard->previous[i]]?:KEY_UNKNOWN,false);
	memzero(keyboard->previous,sizeof(keyboard->previous));
	input_sync(&keyboard->input);
}

static int usb_hid_keyboard_output(input_dev*input,unsigned type,unsigned code,int value){
	usb_hid_keyboard*keyboard=input_get_drvdata(input);
	unsigned bit;
	if(unlikely(!keyboard||type!=EV_LED))return ENOTSUP;
	switch(code){
		case LED_NUML:bit=0U;break;
		case LED_CAPSL:bit=1U;break;
		case LED_SCROLLL:bit=2U;break;
		default:return ENOTSUP;
	}
	if(value)keyboard->leds|=BIT(bit);
	else keyboard->leds&=~BIT(bit);
	return usb_control_msg(
		keyboard->interface->udev,USB_DIR_OUT|USB_TYPE_CLASS|USB_RECIP_INTERFACE,
		HID_REQ_SET_REPORT,(uint16_t)HID_OUTPUT_REPORT<<8,keyboard->interface->number,
		&keyboard->leds,sizeof(keyboard->leds),NULL
	);
}

static int usb_hid_keyboard_worker(void*arg){
	usb_hid_keyboard*keyboard=arg;
	while(!__atomic_load_n(&keyboard->stopping,__ATOMIC_ACQUIRE)){
		/* No URB, input lock or HCD operation is retained at this boundary. */
		sched_handoff_checkpoint();
		usb_urb urb;
		int r;
		memzero(keyboard->report,sizeof(keyboard->report));
		usb_init_urb(&urb);
		usb_fill_int_urb(
			&urb,keyboard->interface->udev,keyboard->endpoint->desc.bEndpointAddress,
			keyboard->report,sizeof(keyboard->report),keyboard->endpoint->desc.bInterval,NULL,NULL
		);
		urb.timeout_ms=HID_POLL_TIMEOUT_MS;
		r=usb_submit_urb(&urb);
		if(__atomic_load_n(&keyboard->stopping,__ATOMIC_ACQUIRE))break;
		if(!r&&urb.actual_length==sizeof(keyboard->report))usb_hid_keyboard_report(keyboard);
		else if(r==ETIMEDOUT||r==EAGAIN)continue;
		else if(r==ENODEV||r==ECANCELED||r==ESHUTDOWN)break;
		else if(r==EPIPE){
			(void)usb_clear_halt(keyboard->interface->udev,keyboard->endpoint->desc.bEndpointAddress);
			task_msleep(10U);
		}else if(r||urb.actual_length)
			task_msleep(10U);
	}
	return 0;
}

static int usb_hid_keyboard_stop(usb_hid_keyboard*keyboard){
	int r;
	if(!keyboard||!keyboard->worker)return 0;
	__atomic_store_n(&keyboard->stopping,true,__ATOMIC_RELEASE);
	(void)task_wake(keyboard->worker);
	do{
		r=task_join(keyboard->worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	keyboard->worker=NULL;
	return 0;
}

static usb_endpoint*usb_hid_keyboard_endpoint(usb_interface*interface){
	usb_host_interface*alt=interface?interface->cur_altsetting:NULL;
	if(!alt)return NULL;
	for(unsigned i=0;i<alt->num_endpoints;i++){
		usb_endpoint*endpoint=&alt->endpoints[i];
		if(usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_INT&&usb_endpoint_dir_in(endpoint))return endpoint;
	}
	return NULL;
}

static int usb_hid_keyboard_configure(usb_hid_keyboard*keyboard){
	usb_device*udev=keyboard->interface->udev;
	input_id id={
		.bustype=BUS_USB,
		.vendor=usb_get_le16(&udev->descriptor.idVendor),
		.product=usb_get_le16(&udev->descriptor.idProduct),
		.version=usb_get_le16(&udev->descriptor.bcdDevice),
	};
	int r;
	memzero(&keyboard->input,sizeof(keyboard->input));
	keyboard->input.name=keyboard->name;
	keyboard->input.phys=keyboard->phys;
	keyboard->input.dev=udev->bus->hcd->dev;
	keyboard->input.driver_data=keyboard;
	keyboard->input.id=id;
	keyboard->input.kind=INPUT_DEVICE_KEYBOARD;
	keyboard->input.output_event=usb_hid_keyboard_output;
	for(unsigned i=0;i<ARRAY_SIZE(usb_hid_keyboard_map);i++)
		if(usb_hid_keyboard_map[i]&&(r=input_set_capability(&keyboard->input,EV_KEY,usb_hid_keyboard_map[i]))!=0)return r;
	if((r=input_set_capability(&keyboard->input,EV_KEY,KEY_UNKNOWN))!=0)return r;
	if((r=input_set_capability(&keyboard->input,EV_MSC,MSC_SCAN))!=0)return r;
	if((r=input_set_capability(&keyboard->input,EV_LED,LED_NUML))!=0)return r;
	if((r=input_set_capability(&keyboard->input,EV_LED,LED_CAPSL))!=0)return r;
	return input_set_capability(&keyboard->input,EV_LED,LED_SCROLLL);
}

static int usb_hid_keyboard_probe(usb_interface*interface,const usb_device_id*id){
	usb_hid_keyboard*keyboard;
	usb_device*udev;
	int r;
	(void)id;
	if(unlikely(!interface||!(udev=interface->udev)))return EINVAL;
	if(unlikely(!(keyboard=zalloc(sizeof(*keyboard)))))return ENOMEM;
	keyboard->interface=interface;
	if(!(keyboard->endpoint=usb_hid_keyboard_endpoint(interface))||keyboard->endpoint->max_packet_size<HID_KEYBOARD_REPORT_SIZE){
		r=ENODEV;
		goto fail;
	}
	snprintf(
		keyboard->name,sizeof(keyboard->name),"USB HID Boot Keyboard %04x:%04x",
		usb_get_le16(&udev->descriptor.idVendor),usb_get_le16(&udev->descriptor.idProduct)
	);
	snprintf(keyboard->phys,sizeof(keyboard->phys),"usb%d-%u/input%u",udev->bus->busnum,udev->port,interface->number);
	if((r=usb_hid_keyboard_configure(keyboard))!=0)goto fail;
	r=usb_control_msg(
		udev,USB_DIR_OUT|USB_TYPE_CLASS|USB_RECIP_INTERFACE,HID_REQ_SET_PROTOCOL,
		HID_BOOT_PROTOCOL,interface->number,NULL,0,NULL
	);
	if(r&&r!=EPIPE&&r!=ENOTSUP)goto fail;
	r=usb_control_msg(
		udev,USB_DIR_OUT|USB_TYPE_CLASS|USB_RECIP_INTERFACE,HID_REQ_SET_IDLE,
		0,interface->number,NULL,0,NULL
	);
	if(r&&r!=EPIPE&&r!=ENOTSUP)goto fail;
	if((r=input_register_device(&keyboard->input))!=0)goto fail;
	keyboard->input_registered=true;
	keyboard->worker=task_create_kernel_ex(
		"usb-hid-keyboard",usb_hid_keyboard_worker,keyboard,TASK_PRIORITY_DEFAULT,false
	);
	if(!keyboard->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(keyboard->worker))!=0)goto fail;
	keyboard->worker_started=true;
	usb_set_intfdata(interface,keyboard);
	log_info("%s: USB HID boot keyboard ready",udev->name);
	return 0;
fail:
	if(keyboard->worker){
		if(!keyboard->worker_started)task_free(keyboard->worker),keyboard->worker=NULL;
		else (void)usb_hid_keyboard_stop(keyboard);
	}
	if(keyboard->input_registered)(void)input_unregister_device(&keyboard->input);
	free(keyboard);
	return r;
}

static void usb_hid_keyboard_disconnect(usb_interface*interface){
	usb_hid_keyboard*keyboard=usb_get_intfdata(interface);
	int r;
	if(!keyboard)return;
	if((r=usb_hid_keyboard_stop(keyboard))!=0){
		log_error("%s: stop USB HID keyboard failed: %s",interface->udev->name,strerror(r));
		return;
	}
	usb_set_intfdata(interface,NULL);
	if(keyboard->input_registered){
		usb_hid_keyboard_release_keys(keyboard);
		(void)input_unregister_device(&keyboard->input);
	}
	free(keyboard);
}

static const usb_device_id usb_hid_keyboard_ids[]={
	{USB_INTERFACE_INFO(USB_CLASS_HID,USB_INTERFACE_SUBCLASS_BOOT,USB_INTERFACE_PROTOCOL_KEYBOARD)},
	{},
};

static usb_driver usb_hid_keyboard_driver={
	.name="usb-hid-keyboard",
	.id_table=usb_hid_keyboard_ids,
	.probe=usb_hid_keyboard_probe,
	.disconnect=usb_hid_keyboard_disconnect,
};

static void usb_hid_keyboard_init(void){
	int r=usb_register_driver(&usb_hid_keyboard_driver);
	if(r&&r!=EEXIST)log_warn("register USB HID keyboard driver failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(usb_hid_keyboard_init);
