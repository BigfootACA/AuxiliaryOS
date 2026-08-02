/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KTOOLS_USB_COMMON_H
#define KTOOLS_USB_COMMON_H

#include"ktools.h"
#include<linux/usb/ch9.h>
#include<linux/usbdevice_fs.h>

typedef struct ktool_usb_device{
	char path[64];
	unsigned busnum;
	unsigned devnum;
	int fd;
	int speed;
	struct usbdevfs_conninfo_ex connection;
	uint8_t*descriptors;
	size_t descriptor_length;
	struct usb_device_descriptor*device;
	uint8_t*configuration;
	size_t configuration_length;
}ktool_usb_device;

typedef int(*ktool_usb_visit_fn)(ktool_usb_device*device,void*data);

uint16_t ktool_usb_u16(const void*value);
void ktool_usb_active_configuration(ktool_usb_device*device,
	const uint8_t**data,size_t*length);
const char*ktool_usb_class_name(unsigned value);
const char*ktool_usb_speed_name(int speed);
unsigned ktool_usb_speed_mbps(int speed);
int ktool_usb_parse_pair(const char*value,int base,unsigned maximum,
	unsigned*first,bool*have_first,unsigned*second,bool*have_second);
int ktool_usb_open(const char*path,ktool_usb_device*device);
void ktool_usb_close(ktool_usb_device*device);
int ktool_usb_scan(ktool_usb_visit_fn visit,void*data);
int ktool_usb_string(ktool_usb_device*device,uint8_t index,char*out,size_t len);
void ktool_usb_print_tree(ktool_usb_device*device,unsigned verbose);

int lsusb_main(int argc,char**argv);
int usb_devices_main(int argc,char**argv);
int usbhid_dump_main(int argc,char**argv);
int usbreset_main(int argc,char**argv);

#endif
