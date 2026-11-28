/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_DRIVERS_INTERACTION_INPUT_HID_H
#define _KERNEL_DRIVERS_INTERACTION_INPUT_HID_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/task/task.h>
#include<kernel/usb/usb.h>
#include<kernel/interaction/input/input.h>
#include<kernel/interaction/input/hid.h>

#define HID_MAX_DESCRIPTOR_SIZE 4096U
#define HID_MAX_BUFFER_SIZE     16384U
#define HID_MAX_REPORT_IDS      256U
#define HID_MAX_REPORT_COUNT    256U
#define HID_MAX_REPORT_SIZE     256U
#define HID_MAX_USAGES          512U
#define HID_POLL_TIMEOUT_MS     100U

#define HID_ITEM_FORMAT_SHORT 0U
#define HID_ITEM_FORMAT_LONG  1U

#define HID_ITEM_TYPE_MAIN     0U
#define HID_ITEM_TYPE_GLOBAL   1U
#define HID_ITEM_TYPE_LOCAL    2U
#define HID_ITEM_TYPE_RESERVED 3U

#define HID_MAIN_ITEM_TAG_INPUT            8U
#define HID_MAIN_ITEM_TAG_OUTPUT           9U
#define HID_MAIN_ITEM_TAG_COLLECTION       10U
#define HID_MAIN_ITEM_TAG_FEATURE          11U
#define HID_MAIN_ITEM_TAG_END_COLLECTION   12U

#define HID_GLOBAL_ITEM_TAG_USAGE_PAGE       0U
#define HID_GLOBAL_ITEM_TAG_LOGICAL_MINIMUM  1U
#define HID_GLOBAL_ITEM_TAG_LOGICAL_MAXIMUM  2U
#define HID_GLOBAL_ITEM_TAG_PHYSICAL_MINIMUM 3U
#define HID_GLOBAL_ITEM_TAG_PHYSICAL_MAXIMUM 4U
#define HID_GLOBAL_ITEM_TAG_UNIT_EXPONENT    5U
#define HID_GLOBAL_ITEM_TAG_UNIT             6U
#define HID_GLOBAL_ITEM_TAG_REPORT_SIZE      7U
#define HID_GLOBAL_ITEM_TAG_REPORT_ID        8U
#define HID_GLOBAL_ITEM_TAG_REPORT_COUNT     9U
#define HID_GLOBAL_ITEM_TAG_PUSH             10U
#define HID_GLOBAL_ITEM_TAG_POP              11U

#define HID_LOCAL_ITEM_TAG_USAGE         0U
#define HID_LOCAL_ITEM_TAG_USAGE_MINIMUM 1U
#define HID_LOCAL_ITEM_TAG_USAGE_MAXIMUM 2U
#define HID_LOCAL_ITEM_TAG_DELIMITER     10U

#define HID_COLLECTION_PHYSICAL    0U
#define HID_COLLECTION_APPLICATION 1U
#define HID_COLLECTION_LOGICAL     2U

#define HID_MAIN_ITEM_CONSTANT  BIT(0)
#define HID_MAIN_ITEM_VARIABLE  BIT(1)
#define HID_MAIN_ITEM_RELATIVE  BIT(2)

#define HID_UP_GENDESK   0x00010000U
#define HID_UP_KEYBOARD  0x00070000U
#define HID_UP_LED       0x00080000U
#define HID_UP_BUTTON    0x00090000U
#define HID_UP_CONSUMER  0x000c0000U
#define HID_UP_DIGITIZER 0x000d0000U
#define HID_USAGE_PAGE   0xffff0000U
#define HID_USAGE_ID     0x0000ffffU

#define HID_GD_POINTER  0x00010001U
#define HID_GD_MOUSE    0x00010002U
#define HID_GD_JOYSTICK 0x00010004U
#define HID_GD_GAMEPAD  0x00010005U
#define HID_GD_KEYBOARD 0x00010006U
#define HID_GD_KEYPAD   0x00010007U
#define HID_GD_MULTIAXIS 0x00010008U
#define HID_GD_X        0x00010030U
#define HID_GD_Y        0x00010031U
#define HID_GD_Z        0x00010032U
#define HID_GD_RX       0x00010033U
#define HID_GD_RY       0x00010034U
#define HID_GD_RZ       0x00010035U
#define HID_GD_SLIDER   0x00010036U
#define HID_GD_DIAL     0x00010037U
#define HID_GD_HAT      0x00010039U
#define HID_GD_WHEEL    0x00010038U
#define HID_GD_SYSTEM_CONTROL    0x00010080U
#define HID_GD_SYSTEM_POWER_DOWN 0x00010081U
#define HID_GD_SYSTEM_SLEEP      0x00010082U
#define HID_GD_SYSTEM_WAKE_UP    0x00010083U
#define HID_CP_CONSUMER_CONTROL  0x000c0001U
#define HID_CP_AC_PAN   0x000c0238U
#define HID_DG_DIGITIZER   0x000d0001U
#define HID_DG_PEN         0x000d0002U
#define HID_DG_LIGHTPEN    0x000d0003U
#define HID_DG_TOUCHSCREEN 0x000d0004U
#define HID_DG_TOUCHPAD    0x000d0005U
#define HID_DG_STYLUS      0x000d0020U
#define HID_DG_FINGER      0x000d0022U
#define HID_DG_TIPPRESSURE 0x000d0030U
#define HID_DG_INRANGE     0x000d0032U
#define HID_DG_TOUCH       0x000d0033U
#define HID_DG_TIPSWITCH   0x000d0042U
#define HID_DG_TIPSWITCH2  0x000d0043U
#define HID_DG_CONFIDENCE  0x000d0047U
#define HID_DG_WIDTH       0x000d0048U
#define HID_DG_HEIGHT      0x000d0049U
#define HID_DG_CONTACTID   0x000d0051U
#define HID_DG_CONTACTCOUNT 0x000d0054U
#define HID_DG_CONTACTMAX  0x000d0055U

#define HID_REQ_GET_REPORT 0x01U
#define HID_REQ_SET_REPORT 0x09U
#define HID_REQ_SET_IDLE   0x0aU
#define HID_INPUT_REPORT   0U
#define HID_OUTPUT_REPORT  1U
#define HID_FEATURE_REPORT 2U
#define HID_REPORT_TYPE_INPUT   1U
#define HID_REPORT_TYPE_OUTPUT  2U
#define HID_REPORT_TYPE_FEATURE 3U

#define HID_MT_REPORT_NONE     0U
#define HID_MT_REPORT_PENDING  1U
#define HID_MT_REPORT_COMPLETE 2U

typedef struct hid_collection hid_collection;
typedef struct hid_device hid_device;
typedef struct hid_field hid_field;
typedef struct hid_ipcbus_object hid_ipcbus_object;
typedef struct hid_mt_state hid_mt_state;
typedef struct hid_report hid_report;
typedef struct hidraw_device hidraw_device;
typedef struct hid_usage hid_usage;

struct hid_usage{
	uint32_t hid;
	unsigned collection_index;
	unsigned type;
	unsigned code;
	unsigned code2;
	bool hat;
	bool mapped;
};

struct hid_field{
	hid_report*report;
	hid_usage*usages;
	int32_t*value;
	int32_t*new_value;
	unsigned maxusage;
	unsigned report_offset;
	unsigned report_size;
	unsigned report_count;
	int32_t logical_minimum;
	int32_t logical_maximum;
	int32_t physical_minimum;
	int32_t physical_maximum;
	uint32_t flags;
};

struct hid_report{
	hid_device*device;
	hid_field**fields;
	unsigned field_count;
	unsigned field_capacity;
	unsigned size;
	uint8_t id;
	uint8_t type;
};

struct hid_collection{
	uint32_t usage;
	int parent_index;
	unsigned type;
};

struct hid_device{
	device*parent;
	input_id id;
	const struct hid_ll_driver*ll_driver;
	void*transport_data;
	usb_interface*interface;
	usb_endpoint*input_endpoint;
	hid_report*reports[3][HID_MAX_REPORT_IDS];
	hid_collection*collections;
	unsigned collection_count;
	unsigned collection_capacity;
	input_dev input;
	task*worker;
	uint8_t*report_descriptor;
	size_t report_descriptor_length;
	uint8_t*input_buffer;
	size_t input_buffer_length;
	char name[96];
	char phys[64];
	bool numbered[3];
	bool stopping;
	bool worker_started;
	bool input_registered;
	hidraw_device*hidraw;
	hid_ipcbus_object*ipcbus;
	hid_mt_state*multitouch;
};

extern int hid_parse_report(hid_device*hid,const uint8_t*data,size_t length);
extern void hid_release_reports(hid_device*hid);
extern input_id hid_get_id(hid_device*hid);
extern device*hid_get_parent(hid_device*hid);
extern void*hid_get_drvdata(hid_device*hid);
extern bool hidinput_map_usage(hid_usage*usage,unsigned flags,unsigned application);
extern int hidinput_hat_axis(int value,int minimum,int maximum,bool horizontal);
extern void hidinput_configure_application(input_dev*input,unsigned application);
extern int hidinput_mt_setup(hid_device*hid,unsigned*application);
extern bool hidinput_mt_map_usage(hid_device*hid,hid_field*field,hid_usage*usage,unsigned application);
extern bool hidinput_mt_usage_owned(hid_device*hid,hid_field*field,hid_usage*usage);
extern unsigned hidinput_mt_report(hid_device*hid,hid_report*report);
extern int hidinput_mt_configure(hid_device*hid);
extern void hidinput_mt_release(hid_device*hid);
extern int hidinput_connect(hid_device*hid);
extern void hidinput_disconnect(hid_device*hid);
extern int hidinput_report(hid_device*hid,uint8_t*data,size_t length);
extern int usbhid_get_report_descriptor(hid_device*hid);
extern int usbhid_start(hid_device*hid);
extern int usbhid_stop(hid_device*hid);
extern void usbhid_release(hid_device*hid);
extern int usbhid_set_output(hid_device*hid,hid_report*report);
extern int usbhid_raw_request(
	hid_device*hid,unsigned report_number,uint8_t*buffer,size_t length,
	unsigned report_type,bool get,size_t*actual
);
extern int hidraw_connect(hid_device*hid);
extern void hidraw_disconnect(hid_device*hid);
extern void hidraw_report_event(hid_device*hid,const uint8_t*data,size_t length);
extern void hidraw_kiosk_guard_transition(void);
extern int hid_ipcbus_connect(hid_device*hid);
extern void hid_ipcbus_disconnect(hid_device*hid);
extern void hid_ipcbus_report(hid_device*hid,const uint8_t*data,size_t length);
extern void hid_ipcbus_guard_transition(void);
extern int hid_ipcbus_path(hid_device*hid,char*buffer,size_t size);

#endif
