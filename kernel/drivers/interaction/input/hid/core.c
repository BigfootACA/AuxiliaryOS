/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"hid.h"
#include<stdlib.h>
#include<string.h>
#include<kernel/video/kiosk-guard.h>

input_id hid_get_id(hid_device*hid){
	if(hid->id.bustype)return hid->id;
	usb_device*dev=hid->interface?hid->interface->udev:NULL;
	return dev?(input_id){.bustype=BUS_USB,.vendor=usb_get_le16(&dev->descriptor.idVendor),
		.product=usb_get_le16(&dev->descriptor.idProduct),.version=usb_get_le16(&dev->descriptor.bcdDevice)}:hid->id;
}

device*hid_get_parent(hid_device*hid){
	if(hid->parent)return hid->parent;
	return hid->interface&&hid->interface->udev&&hid->interface->udev->bus?
		hid->interface->udev->bus->hcd->dev:NULL;
}

void*hid_get_drvdata(hid_device*hid){return hid->transport_data;}

hid_device*hid_allocate_device(device*parent,const input_id*id,const char*name,const char*phys,
	const struct hid_ll_driver*driver,void*data){
	if(!id||!id->bustype||!name||!phys||!driver){errno=EINVAL;return NULL;}
	hid_device*hid=zalloc(sizeof(*hid));
	if(!hid)return NULL;
	hid->parent=parent;hid->id=*id;hid->ll_driver=driver;hid->transport_data=data;
	strlcpy(hid->name,name,sizeof(hid->name));strlcpy(hid->phys,phys,sizeof(hid->phys));
	return hid;
}

int hid_add_device(hid_device*hid,const uint8_t*descriptor,size_t len){
	if(!hid||!descriptor||!len||len>HID_MAX_DESCRIPTOR_SIZE||hid->input_registered||hid->hidraw)return EINVAL;
	int r=hid_parse_report(hid,descriptor,len);
	if(!r)r=hidraw_connect(hid);
	if(!r)r=hidinput_connect(hid);
	if(!r)r=hid_ipcbus_connect(hid);
	if(r){
		hid_ipcbus_disconnect(hid);
		hidinput_disconnect(hid);
		hidraw_disconnect(hid);
		hid_release_reports(hid);
	}
	return r;
}

void hid_destroy_device(hid_device*hid){
	if(!hid)return;
	hid_ipcbus_disconnect(hid);
	hidinput_disconnect(hid);
	hidraw_disconnect(hid);
	hid_release_reports(hid);
	free(hid);
}

int hid_input_report(hid_device*hid,uint8_t*data,size_t len){
	if(!hid||!hid->input_registered||!data)return ENODEV;
	if(kiosk_guard_input_check(false))return EPERM;
	hidraw_report_event(hid,data,len);
	hid_ipcbus_report(hid,data,len);
	return hidinput_report(hid,data,len);
}

int hid_raw_request(hid_device*hid,unsigned id,uint8_t*data,size_t len,unsigned type,bool get,size_t*actual){
	if(!hid||!data||!len||!actual||type>HID_FEATURE_REPORT||id>255)return EINVAL;
	if(kiosk_guard_input_check(!get))return EPERM;
	if(hid->ll_driver)return hid->ll_driver->raw_request?
		hid->ll_driver->raw_request(hid,id,data,len,type,get,actual):ENOTSUP;
	return hid->interface?usbhid_raw_request(hid,id,data,len,type,get,actual):ENOTSUP;
}
