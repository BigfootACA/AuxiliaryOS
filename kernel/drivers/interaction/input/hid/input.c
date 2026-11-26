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

typedef struct hid_consumer_key{
	uint16_t usage;
	uint16_t code;
}hid_consumer_key;

static const hid_consumer_key hid_consumer_keys[]={
	{0x030,KEY_POWER},{0x031,KEY_RESTART},{0x032,KEY_SLEEP},{0x034,KEY_SLEEP},{0x035,KEY_KBDILLUMTOGGLE},{0x036,BTN_MISC},
	{0x040,KEY_MENU},{0x041,KEY_SELECT},{0x042,KEY_UP},{0x043,KEY_DOWN},{0x044,KEY_LEFT},{0x045,KEY_RIGHT},{0x046,KEY_ESC},
	{0x047,KEY_KPPLUS},{0x048,KEY_KPMINUS},{0x060,KEY_INFO},{0x061,KEY_SUBTITLE},{0x063,KEY_VCR},{0x065,KEY_CAMERA},{0x069,KEY_RED},
	{0x06a,KEY_GREEN},{0x06b,KEY_BLUE},{0x06c,KEY_YELLOW},{0x06d,KEY_ASPECT_RATIO},{0x06f,KEY_BRIGHTNESSUP},
	{0x070,KEY_BRIGHTNESSDOWN},{0x072,KEY_BRIGHTNESS_TOGGLE},{0x073,KEY_BRIGHTNESS_MIN},{0x074,KEY_BRIGHTNESS_MAX},
	{0x075,KEY_BRIGHTNESS_AUTO},{0x076,KEY_CAMERA_ACCESS_ENABLE},{0x077,KEY_CAMERA_ACCESS_DISABLE},{0x078,KEY_CAMERA_ACCESS_TOGGLE},
	{0x079,KEY_KBDILLUMUP},{0x07a,KEY_KBDILLUMDOWN},{0x07c,KEY_KBDILLUMTOGGLE},{0x082,KEY_VIDEO_NEXT},{0x083,KEY_LAST},
	{0x084,KEY_ENTER},{0x088,KEY_PC},{0x089,KEY_TV},{0x08a,KEY_WWW},{0x08b,KEY_DVD},{0x08c,KEY_PHONE},{0x08d,KEY_PROGRAM},
	{0x08e,KEY_VIDEOPHONE},{0x08f,KEY_GAMES},{0x090,KEY_MEMO},{0x091,KEY_CD},{0x092,KEY_VCR},{0x093,KEY_TUNER},
	{0x094,KEY_EXIT},{0x095,KEY_HELP},{0x096,KEY_TAPE},{0x097,KEY_TV2},{0x098,KEY_SAT},{0x09a,KEY_PVR},
	{0x09c,KEY_CHANNELUP},{0x09d,KEY_CHANNELDOWN},{0x0a0,KEY_VCR2},{0x0b0,KEY_PLAY},{0x0b1,KEY_PAUSE},
	{0x0b2,KEY_RECORD},{0x0b3,KEY_FASTFORWARD},{0x0b4,KEY_REWIND},{0x0b5,KEY_NEXTSONG},{0x0b6,KEY_PREVIOUSSONG},
	{0x0b7,KEY_STOPCD},{0x0b8,KEY_EJECTCD},{0x0b9,KEY_SHUFFLE},{0x0bc,KEY_MEDIA_REPEAT},{0x0bf,KEY_SLOW},
	{0x0cd,KEY_PLAYPAUSE},{0x0cf,KEY_VOICECOMMAND},{0x0d8,KEY_DICTATE},{0x0d9,KEY_EMOJI_PICKER},{0x0e2,KEY_MUTE},
	{0x0e5,KEY_BASSBOOST},{0x0e9,KEY_VOLUMEUP},{0x0ea,KEY_VOLUMEDOWN},{0x0f5,KEY_SLOW},{0x181,KEY_BUTTONCONFIG},
	{0x182,KEY_BOOKMARKS},{0x183,KEY_CONFIG},{0x184,KEY_WORDPROCESSOR},{0x185,KEY_EDITOR},{0x186,KEY_SPREADSHEET},
	{0x187,KEY_GRAPHICSEDITOR},{0x188,KEY_PRESENTATION},{0x189,KEY_DATABASE},{0x18a,KEY_MAIL},{0x18b,KEY_NEWS},
	{0x18c,KEY_VOICEMAIL},{0x18d,KEY_ADDRESSBOOK},{0x18e,KEY_CALENDAR},{0x18f,KEY_TASKMANAGER},{0x190,KEY_JOURNAL},
	{0x191,KEY_FINANCE},{0x192,KEY_CALC},{0x193,KEY_PLAYER},{0x194,KEY_FILE},{0x196,KEY_WWW},{0x199,KEY_CHAT},
	{0x19c,KEY_LOGOFF},{0x19e,KEY_COFFEE},{0x19f,KEY_CONTROLPANEL},{0x1a2,KEY_APPSELECT},{0x1a3,KEY_NEXT},
	{0x1a4,KEY_PREVIOUS},{0x1a6,KEY_HELP},{0x1a7,KEY_DOCUMENTS},{0x1ab,KEY_SPELLCHECK},{0x1ae,KEY_KEYBOARD},
	{0x1b1,KEY_SCREENSAVER},{0x1b4,KEY_FILE},{0x1b6,KEY_IMAGES},{0x1b7,KEY_AUDIO},{0x1b8,KEY_VIDEO},{0x1bc,KEY_MESSENGER},
	{0x1bd,KEY_INFO},{0x1cb,KEY_ASSISTANT},{0x1cc,KEY_ACTION_ON_SELECTION},{0x1cd,KEY_CONTEXTUAL_INSERT},
	{0x1ce,KEY_CONTEXTUAL_QUERY},{0x201,KEY_NEW},{0x202,KEY_OPEN},{0x203,KEY_CLOSE},{0x204,KEY_EXIT},{0x207,KEY_SAVE},
	{0x208,KEY_PRINT},{0x209,KEY_PROPS},{0x21a,KEY_UNDO},{0x21b,KEY_COPY},{0x21c,KEY_CUT},{0x21d,KEY_PASTE},
	{0x21f,KEY_FIND},{0x221,KEY_SEARCH},{0x222,KEY_GOTO},{0x223,KEY_HOMEPAGE},{0x224,KEY_BACK},{0x225,KEY_FORWARD},
	{0x226,KEY_STOP},{0x227,KEY_REFRESH},{0x22a,KEY_BOOKMARKS},{0x22d,KEY_ZOOMIN},{0x22e,KEY_ZOOMOUT},
	{0x22f,KEY_ZOOMRESET},{0x232,KEY_FULL_SCREEN},{0x233,KEY_SCROLLUP},{0x234,KEY_SCROLLDOWN},{0x23d,KEY_EDIT},
	{0x25f,KEY_CANCEL},{0x269,KEY_INSERT},{0x26a,KEY_DELETE},{0x279,KEY_REDO},{0x289,KEY_REPLY},{0x28b,KEY_FORWARDMAIL},
	{0x28c,KEY_SEND},{0x29d,KEY_KBD_LAYOUT_NEXT},{0x29f,KEY_SCALE},{0x2a2,KEY_ALL_APPLICATIONS},
	{0x2c7,KEY_KBDINPUTASSIST_PREV},{0x2c8,KEY_KBDINPUTASSIST_NEXT},{0x2c9,KEY_KBDINPUTASSIST_PREVGROUP},
	{0x2ca,KEY_KBDINPUTASSIST_NEXTGROUP},{0x2cb,KEY_KBDINPUTASSIST_ACCEPT},{0x2cc,KEY_KBDINPUTASSIST_CANCEL},
};

static bool hidinput_map_consumer_key(hid_usage*usage,unsigned id){
	for(size_t index=0;index<ARRAY_SIZE(hid_consumer_keys);index++)if(hid_consumer_keys[index].usage==id){
		usage->type=EV_KEY,usage->code=hid_consumer_keys[index].code,usage->mapped=true;
		return true;
	}
	return false;
}

static unsigned hidinput_gamepad_button(unsigned id,unsigned application){
	unsigned code;
	if(!id)return 0;
	code=id-1U;
	if(code<=0x0fU)
		code+=application==HID_GD_JOYSTICK?BTN_JOYSTICK:BTN_GAMEPAD;
	else code+=BTN_TRIGGER_HAPPY-0x10U;
	return code<=KEY_MAX?code:0;
}

static bool hidinput_gamepad_application(unsigned application){
	return application==HID_GD_GAMEPAD||application==HID_GD_JOYSTICK||
		application==HID_GD_MULTIAXIS;
}

static unsigned hid_usage_application(hid_device*hid,hid_field*field){
	int index;
	unsigned application=0,physical=0;
	if(!hid||!field||!field->maxusage||!hid->collection_count)return 0;
	index=(int)field->usages[0].collection_index;
	if(index<0||(unsigned)index>=hid->collection_count)return 0;
	while(index>=0){
		if(hid->collections[index].type==HID_COLLECTION_APPLICATION){
			application=hid->collections[index].usage;
			break;
		}
		if(hid->collections[index].type==HID_COLLECTION_PHYSICAL&&
			hidinput_gamepad_application(hid->collections[index].usage))
			physical=hid->collections[index].usage;
		index=hid->collections[index].parent_index;
	}
	return physical?:application;
}

bool hidinput_map_usage(hid_usage*usage,unsigned flags,unsigned application){
	uint32_t page;
	unsigned id;
	if(!usage)return false;
	page=usage->hid&HID_USAGE_PAGE,id=usage->hid&HID_USAGE_ID;
	usage->type=usage->code=usage->code2=0;
	usage->hat=false,usage->mapped=false;
	switch(page){
		case HID_UP_KEYBOARD:
			if(id>=4U&&id<256U){
				usage->type=EV_KEY,usage->code=hid_keyboard_keycodes[id]?:KEY_UNKNOWN;
				usage->mapped=true;
			}
			break;
		case HID_UP_BUTTON:
			if(hidinput_gamepad_application(application)){
				unsigned code=hidinput_gamepad_button(id,application);
				if(code)usage->type=EV_KEY,usage->code=code,usage->mapped=true;
			}else if(id>=1U&&id<=BTN_TASK-BTN_LEFT+1U)
				usage->type=EV_KEY,usage->code=BTN_LEFT+id-1U,usage->mapped=true;
			break;
		case HID_UP_CONSUMER:
			if(id==0x0e0U)usage->type=EV_ABS,usage->code=ABS_VOLUME,usage->mapped=true;
			else if(id==(HID_CP_AC_PAN&HID_USAGE_ID))usage->type=EV_REL,usage->code=REL_HWHEEL,usage->mapped=true;
			else (void)hidinput_map_consumer_key(usage,id);
			break;
		case HID_UP_GENDESK:
			switch(id){
				case 0x30U:usage->type=flags&HID_MAIN_ITEM_RELATIVE?EV_REL:EV_ABS,usage->code=ABS_X;break;
				case 0x31U:usage->type=flags&HID_MAIN_ITEM_RELATIVE?EV_REL:EV_ABS,usage->code=ABS_Y;break;
				case 0x32U:usage->type=EV_ABS,usage->code=ABS_Z;break;
				case 0x33U:usage->type=EV_ABS,usage->code=ABS_RX;break;
				case 0x34U:usage->type=EV_ABS,usage->code=ABS_RY;break;
				case 0x35U:usage->type=EV_ABS,usage->code=ABS_RZ;break;
				case 0x39U:
					if(hidinput_gamepad_application(application)){
						usage->type=EV_ABS;
						usage->code=ABS_HAT0X;
						usage->code2=ABS_HAT0Y;
						usage->hat=true;
					}
				break;
				case HID_GD_DIAL&HID_USAGE_ID:
					if(flags&HID_MAIN_ITEM_RELATIVE)usage->type=EV_REL,usage->code=REL_DIAL;
					else usage->type=EV_ABS,usage->code=ABS_RUDDER;
					break;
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

int hidinput_hat_axis(int value,int minimum,int maximum,bool horizontal){
	static const int8_t axis[][2]={
		{0,0},{0,-1},{1,-1},{1,0},{1,1},{0,1},{-1,1},{-1,0},{-1,-1},
	};
	int64_t range,offset,direction;
	if(maximum<=minimum)return 0;
	range=(int64_t)maximum-(int64_t)minimum+1;
	offset=(int64_t)value-(int64_t)minimum;
	if(offset<0||offset>=range)return 0;
	direction=offset*8/range+1;
	if(direction<1||direction>8)return 0;
	return axis[direction][horizontal?0:1];
}

void hidinput_configure_application(input_dev*input,unsigned application){
	if(unlikely(!input))return;
	input->kind=INPUT_DEVICE_GENERIC;
	input->properties=0;
	switch(application){
		case HID_GD_JOYSTICK:case HID_GD_GAMEPAD:input->kind=INPUT_DEVICE_GAMEPAD;break;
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
	for(unsigned i=0;i<field->report_count;i++){
		int64_t index=(int64_t)field->new_value[i]-(int64_t)min;
		if(index<0||index>=(int64_t)field->maxusage)continue;
		hid_usage*usage=&field->usages[index];
		unsigned id=usage->hid&HID_USAGE_ID;
		if((usage->hid&HID_USAGE_PAGE)==HID_UP_KEYBOARD&&id>=1U&&id<=3U)return;
	}
	for(unsigned i=0;i<field->report_count;i++){
		int32_t old=field->value[i],current=field->new_value[i];
		int64_t old_index=(int64_t)old-(int64_t)min;
		if(old_index>=0&&old_index<(int64_t)field->maxusage&&
			!hid_usage_in_array(field->new_value,field->report_count,old)){
			hid_usage*usage=&field->usages[old_index];
			if(usage->mapped)input_event(&hid->input,usage->type,usage->code,0);
		}
		int64_t current_index=(int64_t)current-(int64_t)min;
		if(current_index>=0&&current_index<(int64_t)field->maxusage&&
			!hid_usage_in_array(field->value,field->report_count,current)){
			hid_usage*usage=&field->usages[current_index];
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
			case EV_ABS:
				if(field->value[i]!=value){
					if(usage->hat){
						input_report_abs(&hid->input,usage->code,
							hidinput_hat_axis(value,field->logical_minimum,
							field->logical_maximum,true));
						input_report_abs(&hid->input,usage->code2,
							hidinput_hat_axis(value,field->logical_minimum,
							field->logical_maximum,false));
					}else input_report_abs(&hid->input,usage->code,value);
				}
				break;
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
				return hid_set_output(hid,report);
			}
		}
	}
	return ENOTSUP;
}

int hidinput_connect(hid_device*hid){
	unsigned application=0;
	bool has_gamepad=false;
	bool has_multiaxis_axes=false,has_multiaxis_buttons=false;
	input_id id;
	int r;
	if(unlikely(!hid))return EINVAL;
	id=hid_get_id(hid);
	memzero(&hid->input,sizeof(hid->input));
	hid->input.name=hid->name;
	hid->input.phys=hid->phys;
	hid->input.dev=hid_get_parent(hid);
	hid->input.driver_data=hid;
	hid->input.id=id;
	hid->input.kind=INPUT_DEVICE_GENERIC;
	hid->input.output_event=hidinput_output_event;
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
				if(field_application==HID_GD_GAMEPAD||field_application==HID_GD_JOYSTICK)
					has_gamepad=true;
			}
			for(unsigned ui=0;ui<field->maxusage;ui++){
				hid_usage*usage=&field->usages[ui];
				(void)hidinput_map_usage(usage,field->flags,field_application);
				(void)hidinput_mt_map_usage(hid,field,usage,field_application);
				if(!usage->mapped||(type!=HID_INPUT_REPORT&&type!=HID_OUTPUT_REPORT))continue;
				if(type==HID_OUTPUT_REPORT&&usage->type!=EV_LED)continue;
				if((r=input_set_capability(&hid->input,usage->type,usage->code))!=0)return r;
				if(field_application==HID_GD_MULTIAXIS){
					if(usage->type==EV_KEY&&usage->code>=BTN_GAMEPAD)
						has_multiaxis_buttons=true;
					if(usage->type==EV_ABS&&
						(usage->code==ABS_X||usage->code==ABS_Y||
						 usage->code==ABS_RX||usage->code==ABS_RY||
						 usage->code==ABS_HAT0X||usage->code==ABS_HAT0Y))
						has_multiaxis_axes=true;
				}
				if(usage->type==EV_ABS){
					int minimum=usage->hat?-1:field->logical_minimum;
					int maximum=usage->hat?1:field->logical_maximum;
					if((r=input_set_abs_params(&hid->input,usage->code,minimum,maximum,0,0,0))!=0)return r;
					if(usage->code2&&((r=input_set_capability(&hid->input,usage->type,usage->code2))!=0||
						(r=input_set_abs_params(&hid->input,usage->code2,-1,1,0,0,0))!=0))return r;
				}
			}
		}
	}
	if(!hid->input.evbit[EV_KEY/64U]&&!hid->input.evbit[EV_REL/64U]&&!hid->input.evbit[EV_ABS/64U])return ENODEV;
	hidinput_configure_application(&hid->input,application);
	if(has_gamepad||(has_multiaxis_axes&&has_multiaxis_buttons))
		hid->input.kind=INPUT_DEVICE_GAMEPAD, hid->input.properties=0;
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
