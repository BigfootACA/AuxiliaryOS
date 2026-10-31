/* SPDX-License-Identifier: GPL-2.0-or-later */
/* HID generic driver adapted from Linux drivers/hid/hid-generic.c. */

#define TAG "hid-generic"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/usb/usb.h>
#include"hid.h"

static int hid_generic_probe(usb_interface*interface,const usb_device_id*id){
	hid_device*hid;
	int r;
	(void)id;
	if(unlikely(!interface||!interface->udev))return EINVAL;
	if(unlikely(!(hid=zalloc(sizeof(*hid)))))return ENOMEM;
	hid->interface=interface;
	snprintf(
		hid->name,sizeof(hid->name),"USB HID %04x:%04x",
		usb_get_le16(&interface->udev->descriptor.idVendor),usb_get_le16(&interface->udev->descriptor.idProduct)
	);
	snprintf(hid->phys,sizeof(hid->phys),"usb%d-%u/input%u",interface->udev->bus->busnum,interface->udev->port,interface->number);
	if((r=usbhid_get_report_descriptor(hid))!=0)goto fail;
	if((r=hidraw_connect(hid))!=0)goto fail;
	r=hidinput_connect(hid);
	if(r&&r!=ENODEV)goto fail;
	if((r=usbhid_start(hid))!=0)goto fail;
	if((r=hid_ipcbus_connect(hid))!=0)goto fail;
	usb_set_intfdata(interface,hid);
	log_info("%s: generic HID input ready",interface->udev->name);
	return 0;
fail:
	if(hid->worker)(void)usbhid_stop(hid);
	hid_ipcbus_disconnect(hid);
	hidinput_disconnect(hid),hidraw_disconnect(hid),usbhid_release(hid),free(hid);
	return r;
}

static void hid_generic_disconnect(usb_interface*interface){
	hid_device*hid=usb_get_intfdata(interface);
	int r;
	if(!hid)return;
	if((r=usbhid_stop(hid))!=0){
		log_error("%s: stop generic HID worker failed: %s",interface->udev->name,strerror(r));
		return;
	}
	usb_set_intfdata(interface,NULL);
	hid_ipcbus_disconnect(hid);
	hidinput_disconnect(hid),hidraw_disconnect(hid),usbhid_release(hid),free(hid);
}

static const usb_device_id hid_generic_ids[]={
	{
		.match_flags=USB_DEVICE_ID_MATCH_INT_CLASS,
		.bInterfaceClass=USB_CLASS_HID,
	},
	{},
};

static usb_driver hid_generic_driver={
	.name="hid-generic",
	.id_table=hid_generic_ids,
	.probe=hid_generic_probe,
	.disconnect=hid_generic_disconnect,
	.fallback=true,
};

static void hid_generic_init(void){
	int r=usb_register_driver(&hid_generic_driver);
	if(r&&r!=EEXIST)log_warn("register generic HID driver failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(hid_generic_init);
