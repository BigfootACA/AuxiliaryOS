/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KTOOLS_USBHID_DUMP_H
#define KTOOLS_USBHID_DUMP_H

#include"usb-common.h"

typedef enum hid_entity{
	HID_ENTITY_DESCRIPTOR=1,
	HID_ENTITY_STREAM=2,
	HID_ENTITY_ALL=3,
}hid_entity;

typedef struct hid_options{
	bool have_bus,have_device,have_vendor,have_product,have_interface;
	bool feedback,paused;
	unsigned bus,device,vendor,product,interface,timeout;
	hid_entity entity;
	unsigned matches,failures;
}hid_options;

extern volatile int hid_stop;
extern volatile int hid_paused;

bool hid_interface_matches(unsigned number,const hid_options*options);
void hid_record_header(ktool_usb_device*device,unsigned interface,const char*kind);
void hid_hex(const uint8_t*data,size_t length);
void hid_configuration(ktool_usb_device*device,const uint8_t**data,size_t*length);
int hid_claim_interface(ktool_usb_device*device,unsigned interface,bool*restore);
int hid_release_interface(ktool_usb_device*device,unsigned interface,bool restore);
void hid_dump_streams(ktool_usb_device*device,hid_options*options);

#endif
