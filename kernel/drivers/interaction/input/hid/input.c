/* SPDX-License-Identifier: GPL-2.0-or-later */
/* HID input translation adapted from Linux drivers/hid/hid-input.c. */

#define TAG "hid-input"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/input/input.h>
#include"hid.h"

static const uint16_t hid_keyboard_keycodes[256]={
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

static unsigned hid_usage_application(hid_device*hid,hid_field*field){
	int index;
	if(!hid||!field||!field->maxusage||!hid->collection_count)return 0;
	index=(int)field->usages[0].collection_index;
	if(index<0||(unsigned)index>=hid->collection_count)return 0;
	while(index>=0&&hid->collections[index].type!=HID_COLLECTION_APPLICATION)
		index=hid->collections[index].parent_index;
	return index>=0?hid->collections[index].usage:0;
}

bool hidinput_map_usage(hid_usage*usage,unsigned flags,unsigned application){
	uint32_t page;
	unsigned id;
	if(!usage)return false;
	page=usage->hid&HID_USAGE_PAGE,id=usage->hid&HID_USAGE_ID;
	usage->type=usage->code=0,usage->mapped=false;
	switch(page){
		case HID_UP_KEYBOARD:
			if(id>=4U&&id<256U){
				usage->type=EV_KEY,usage->code=hid_keyboard_keycodes[id]?:KEY_UNKNOWN;
				usage->mapped=true;
			}
			break;
		case HID_UP_BUTTON:
			if(id>=1U&&id<=BTN_TASK-BTN_LEFT+1U)
				usage->type=EV_KEY,usage->code=BTN_LEFT+id-1U,usage->mapped=true;
			break;
		case HID_UP_CONSUMER:
		switch(id){
			case 0x30U:usage->type=EV_KEY,usage->code=KEY_POWER;break;
			case 0x32U:case 0x34U:usage->type=EV_KEY,usage->code=KEY_SLEEP;break;
			case 0x35U:usage->type=EV_KEY,usage->code=KEY_KBDILLUMTOGGLE;break;
			case 0x6fU:usage->type=EV_KEY,usage->code=KEY_BRIGHTNESSUP;break;
			case 0x70U:usage->type=EV_KEY,usage->code=KEY_BRIGHTNESSDOWN;break;
			case 0x79U:usage->type=EV_KEY,usage->code=KEY_KBDILLUMUP;break;
			case 0x7aU:usage->type=EV_KEY,usage->code=KEY_KBDILLUMDOWN;break;
			case 0x7cU:usage->type=EV_KEY,usage->code=KEY_KBDILLUMTOGGLE;break;
			case 0x8aU:usage->type=EV_KEY,usage->code=KEY_WWW;break;
			case 0xb0U:usage->type=EV_KEY,usage->code=KEY_PLAY;break;
			case 0xb2U:usage->type=EV_KEY,usage->code=KEY_RECORD;break;
			case 0xb3U:usage->type=EV_KEY,usage->code=KEY_FASTFORWARD;break;
			case 0xb4U:usage->type=EV_KEY,usage->code=KEY_REWIND;break;
			case 0xe9U:usage->type=EV_KEY,usage->code=KEY_VOLUMEUP;break;
			case 0xeaU:usage->type=EV_KEY,usage->code=KEY_VOLUMEDOWN;break;
			case 0xe2U:usage->type=EV_KEY,usage->code=KEY_MUTE;break;
			case 0xcdU:usage->type=EV_KEY,usage->code=KEY_PLAYPAUSE;break;
			case 0xb5U:usage->type=EV_KEY,usage->code=KEY_NEXTSONG;break;
			case 0xb6U:usage->type=EV_KEY,usage->code=KEY_PREVIOUSSONG;break;
			case 0xb7U:usage->type=EV_KEY,usage->code=KEY_STOPCD;break;
			case 0x221U:usage->type=EV_KEY,usage->code=KEY_SEARCH;break;
			case 0x223U:usage->type=EV_KEY,usage->code=KEY_HOMEPAGE;break;
			case 0x224U:usage->type=EV_KEY,usage->code=KEY_BACK;break;
			case 0x225U:usage->type=EV_KEY,usage->code=KEY_FORWARD;break;
			case 0x227U:usage->type=EV_KEY,usage->code=KEY_REFRESH;break;
			case 0x22aU:usage->type=EV_KEY,usage->code=KEY_BOOKMARKS;break;
			case HID_CP_AC_PAN&HID_USAGE_ID:usage->type=EV_REL,usage->code=REL_HWHEEL;break;
			default:break;
		}
			if(usage->type==EV_KEY||usage->type==EV_REL)usage->mapped=true;
			break;
		case HID_UP_GENDESK:
			switch(id){
				case 0x30U:usage->type=flags&HID_MAIN_ITEM_RELATIVE?EV_REL:EV_ABS,usage->code=ABS_X;break;
				case 0x31U:usage->type=flags&HID_MAIN_ITEM_RELATIVE?EV_REL:EV_ABS,usage->code=ABS_Y;break;
				case 0x38U:usage->type=EV_REL,usage->code=REL_WHEEL;break;
				case HID_GD_SYSTEM_POWER_DOWN&HID_USAGE_ID:usage->type=EV_KEY,usage->code=KEY_POWER;break;
				case HID_GD_SYSTEM_SLEEP&HID_USAGE_ID:usage->type=EV_KEY,usage->code=KEY_SLEEP;break;
				case HID_GD_SYSTEM_WAKE_UP&HID_USAGE_ID:usage->type=EV_KEY,usage->code=KEY_WAKEUP;break;
				default:break;
			}
			if(usage->type==EV_KEY||usage->type==EV_REL||usage->type==EV_ABS)usage->mapped=true;
			break;
		case HID_UP_DIGITIZER:
			switch(id){
				case HID_DG_TIPPRESSURE&HID_USAGE_ID:usage->type=EV_ABS,usage->code=ABS_PRESSURE;break;
				case HID_DG_INRANGE&HID_USAGE_ID:
					usage->type=EV_KEY;
					usage->code=application==HID_DG_TOUCHSCREEN||application==HID_DG_TOUCHPAD?BTN_TOOL_FINGER:BTN_TOOL_PEN;
					break;
				case HID_DG_TOUCH&HID_USAGE_ID:
				case HID_DG_TIPSWITCH&HID_USAGE_ID:
				case HID_DG_TIPSWITCH2&HID_USAGE_ID:usage->type=EV_KEY,usage->code=BTN_TOUCH;break;
				default:break;
			}
			if(usage->type==EV_KEY||usage->type==EV_ABS)usage->mapped=true;
			break;
		case HID_UP_LED:
			switch(id){
				case 1U:usage->type=EV_LED,usage->code=LED_NUML;break;
				case 2U:usage->type=EV_LED,usage->code=LED_CAPSL;break;
				case 3U:usage->type=EV_LED,usage->code=LED_SCROLLL;break;
				default:break;
			}
			if(usage->type==EV_LED)usage->mapped=true;
			break;
		default:break;
	}
	return usage->mapped;
}

void hidinput_configure_application(input_dev*input,unsigned application){
	if(unlikely(!input))return;
	input->kind=INPUT_DEVICE_GENERIC;
	input->properties=0;
	switch(application){
		case HID_GD_KEYBOARD:case HID_GD_KEYPAD:input->kind=INPUT_DEVICE_KEYBOARD;break;
		case HID_GD_POINTER:case HID_GD_MOUSE:
			input->kind=INPUT_DEVICE_MOUSE,input->properties=INPUT_PROP_POINTER;
			break;
		case HID_DG_TOUCHSCREEN:
			input->kind=INPUT_DEVICE_TOUCHSCREEN,input->properties=INPUT_PROP_DIRECT;
			break;
		case HID_DG_TOUCHPAD:
			input->kind=INPUT_DEVICE_TOUCHPAD,input->properties=INPUT_PROP_POINTER;
			break;
		case HID_DG_DIGITIZER:case HID_DG_PEN:case HID_DG_LIGHTPEN:case HID_DG_STYLUS:
			input->kind=INPUT_DEVICE_TABLET,input->properties=INPUT_PROP_POINTER;
			break;
		case HID_GD_SYSTEM_CONTROL:input->kind=INPUT_DEVICE_BUTTONS;break;
		case HID_CP_CONSUMER_CONTROL:input->kind=INPUT_DEVICE_REMOTE_CONTROL;break;
	}
}

static uint32_t hid_get_bits(const uint8_t*data,unsigned offset,unsigned size){
	uint32_t value=0;
	if(size>32U)return 0;
	for(unsigned bit=0;bit<size;bit++)
		if(data[(offset+bit)/8U]&BIT((offset+bit)%8U))value|=BIT(bit);
	return value;
}

static int32_t hid_signed_value(uint32_t value,unsigned size){
	if(size&&size<32U&&(value&BIT(size-1U)))value|=~0U<<size;
	return (int32_t)value;
}

static bool hid_usage_in_array(const int32_t*values,unsigned count,int32_t value){
	for(unsigned i=0;i<count;i++)if(values[i]==value)return true;
	return false;
}

static void hid_report_array_field(hid_device*hid,hid_field*field){
	int32_t min=field->logical_minimum;
	for(unsigned i=0;i<field->report_count;i++)if(field->new_value[i]>=min&&field->new_value[i]-min<(int32_t)field->maxusage){
		hid_usage*usage=&field->usages[field->new_value[i]-min];
		unsigned id=usage->hid&HID_USAGE_ID;
		if((usage->hid&HID_USAGE_PAGE)==HID_UP_KEYBOARD&&id>=1U&&id<=3U)return;
	}
	for(unsigned i=0;i<field->report_count;i++){
		int32_t old=field->value[i],current=field->new_value[i];
		if(old>=min&&old-min<(int32_t)field->maxusage&&!hid_usage_in_array(field->new_value,field->report_count,old)){
			hid_usage*usage=&field->usages[old-min];
			if(usage->mapped)input_event(&hid->input,usage->type,usage->code,0);
		}
		if(current>=min&&current-min<(int32_t)field->maxusage&&!hid_usage_in_array(field->value,field->report_count,current)){
			hid_usage*usage=&field->usages[current-min];
			if(usage->mapped)input_event(&hid->input,usage->type,usage->code,1);
		}
	}
}

static void hid_decode_field(hid_field*field,const uint8_t*data){
	if(!field||!data)return;
	for(unsigned i=0;i<field->report_count;i++){
		uint32_t raw=hid_get_bits(data,field->report_offset+i*field->report_size,field->report_size);
		field->new_value[i]=field->logical_minimum<0?hid_signed_value(raw,field->report_size):(int32_t)raw;
	}
}

static bool hid_report_field(hid_device*hid,hid_field*field){
	bool changed=false;
	if(!(field->flags&HID_MAIN_ITEM_VARIABLE))hid_report_array_field(hid,field);
	else for(unsigned i=0;i<field->report_count;i++){
		hid_usage*usage=i<field->maxusage?&field->usages[i]:NULL;
		int32_t value=field->new_value[i];
		if(!usage||!usage->mapped||hidinput_mt_usage_owned(hid,field,usage))continue;
		if(field->value[i]!=value)changed=true;
		switch(usage->type){
			case EV_KEY:if(field->value[i]!=value)input_report_key(&hid->input,usage->code,!!value);break;
			case EV_REL:input_report_rel(&hid->input,usage->code,value);break;
			case EV_ABS:if(field->value[i]!=value)input_report_abs(&hid->input,usage->code,value);break;
			default:break;
		}
	}
	memcpy(field->value,field->new_value,field->report_count*sizeof(*field->value));
	return changed;
}

static int hidinput_output_event(input_dev*input,unsigned type,unsigned code,int value){
	hid_device*hid=input_get_drvdata(input);
	if(!hid||type!=EV_LED)return ENOTSUP;
	for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++){
		hid_report*report=hid->reports[HID_OUTPUT_REPORT][id];
		if(!report)continue;
		for(unsigned fi=0;fi<report->field_count;fi++){
			hid_field*field=report->fields[fi];
			for(unsigned ui=0;ui<field->maxusage;ui++)if(field->usages[ui].mapped&&
				field->usages[ui].type==EV_LED&&field->usages[ui].code==code){
				unsigned index=ui<field->report_count?ui:field->report_count-1U;
				field->value[index]=value?1:0;
				return usbhid_set_output(hid,report);
			}
		}
	}
	return ENOTSUP;
}

int hidinput_connect(hid_device*hid){
	unsigned application=0;
	int r;
	if(unlikely(!hid))return EINVAL;
	hid->input=(input_dev){
		.name=hid->name,
		.phys=hid->phys,
		.dev=hid->interface->udev->bus->hcd->dev,
		.driver_data=hid,
		.id={
			.bustype=BUS_USB,
			.vendor=usb_get_le16(&hid->interface->udev->descriptor.idVendor),
			.product=usb_get_le16(&hid->interface->udev->descriptor.idProduct),
			.version=usb_get_le16(&hid->interface->udev->descriptor.bcdDevice),
		},
		.kind=INPUT_DEVICE_GENERIC,
		.output_event=hidinput_output_event,
	};
	r=hidinput_mt_setup(hid,&application);
	if(r&&r!=ENODEV)return r;
	for(unsigned type=0;type<3U;type++)for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++){
		hid_report*report=hid->reports[type][id];
		if(!report)continue;
		for(unsigned fi=0;fi<report->field_count;fi++){
			hid_field*field=report->fields[fi];
			uint32_t field_application=0;
			if(field->flags&HID_MAIN_ITEM_CONSTANT)continue;
			if(type==HID_INPUT_REPORT){
				field_application=hid_usage_application(hid,field);
				if(!application)application=field_application;
			}
			for(unsigned ui=0;ui<field->maxusage;ui++){
				hid_usage*usage=&field->usages[ui];
				(void)hidinput_map_usage(usage,field->flags,field_application);
				(void)hidinput_mt_map_usage(hid,field,usage,field_application);
				if(!usage->mapped||(type!=HID_INPUT_REPORT&&type!=HID_OUTPUT_REPORT))continue;
				if(type==HID_OUTPUT_REPORT&&usage->type!=EV_LED)continue;
				if((r=input_set_capability(&hid->input,usage->type,usage->code))!=0)return r;
				if(usage->type==EV_ABS&&(r=input_set_abs_params(&hid->input,usage->code,
					field->logical_minimum,field->logical_maximum,0,0,0))!=0)return r;
			}
		}
	}
	if(!hid->input.evbit[EV_KEY/64U]&&!hid->input.evbit[EV_REL/64U]&&!hid->input.evbit[EV_ABS/64U])return ENODEV;
	hidinput_configure_application(&hid->input,application);
	if((r=hidinput_mt_configure(hid))!=0)return r;
	if((r=input_register_device(&hid->input))!=0)return r;
	hid->input_registered=true;
	return 0;
}

void hidinput_disconnect(hid_device*hid){
	if(!hid)return;
	if(hid->input_registered){
		(void)input_unregister_device(&hid->input);
		hid->input_registered=false;
	}
	hidinput_mt_release(hid);
}

int hidinput_report(hid_device*hid,uint8_t*data,size_t length){
	hid_report*report;
	unsigned id=0;
	unsigned mt_result;
	bool changed=false;
	if(unlikely(!hid||!data||!length))return EINVAL;
	if(hid->numbered[HID_INPUT_REPORT])id=data[0],data++,length--;
	if(!(report=hid->reports[HID_INPUT_REPORT][id]))return ENODEV;
	if(length<(report->size+7U)/8U)return EMSGSIZE;
	if(!hid->input_registered)return 0;
	for(unsigned i=0;i<report->field_count;i++)hid_decode_field(report->fields[i],data);
	mt_result=hidinput_mt_report(hid,report);
	for(unsigned i=0;i<report->field_count;i++)changed=hid_report_field(hid,report->fields[i])||changed;
	if(mt_result!=HID_MT_REPORT_PENDING&&(changed||report->field_count||mt_result==HID_MT_REPORT_COMPLETE))input_sync(&hid->input);
	return 0;
}
