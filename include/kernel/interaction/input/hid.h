/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_INTERACTION_INPUT_HID_H
#define _KERNEL_INTERACTION_INPUT_HID_H
#include<kernel/interaction/input/input.h>

typedef struct hid_device hid_device;
typedef struct hid_report hid_report;
struct hid_ll_driver{
	int(*raw_request)(hid_device*hid,unsigned id,uint8_t*data,size_t len,unsigned type,bool get,size_t*actual);
};

extern hid_device*hid_allocate_device(device*parent,const input_id*id,const char*name,const char*phys,
	const struct hid_ll_driver*driver,void*data);
extern int hid_add_device(hid_device*hid,const uint8_t*descriptor,size_t len);
extern void hid_destroy_device(hid_device*hid);
extern int hid_input_report(hid_device*hid,uint8_t*data,size_t len);
extern int hid_raw_request(hid_device*hid,unsigned id,uint8_t*data,size_t len,unsigned type,bool get,size_t*actual);
extern int hid_set_output(hid_device*hid,hid_report*report);
extern input_id hid_get_id(hid_device*hid);
extern device*hid_get_parent(hid_device*hid);
extern void*hid_get_drvdata(hid_device*hid);
#endif
