/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Generic HID multitouch translation adapted from Linux hid-multitouch.c. */

#define TAG "hid-multitouch"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/interaction/input/input.h>
#include"hid.h"

#define HID_MT_DEFAULT_CONTACTS 10U

#define HID_MT_HAVE_ID         BIT(0)
#define HID_MT_HAVE_TIP        BIT(1)
#define HID_MT_HAVE_IN_RANGE   BIT(2)
#define HID_MT_HAVE_CONFIDENCE BIT(3)
#define HID_MT_HAVE_X          BIT(4)
#define HID_MT_HAVE_Y          BIT(5)
#define HID_MT_HAVE_PRESSURE   BIT(6)
#define HID_MT_HAVE_WIDTH      BIT(7)
#define HID_MT_HAVE_HEIGHT     BIT(8)

typedef struct hid_mt_contact{
	unsigned collection_index;
	unsigned occurrence;
	uint32_t present;
	int32_t id;
	int32_t tip;
	int32_t in_range;
	int32_t confidence;
	int32_t x;
	int32_t y;
	int32_t pressure;
	int32_t width;
	int32_t height;
}hid_mt_contact;

struct hid_mt_state{
	unsigned application;
	unsigned slot_count;
	unsigned expected_contacts;
	unsigned received_contacts;
	int slot_contact_ids[INPUT_MT_MAX_SLOTS];
	int coordinate_min_x;
	int coordinate_max_x;
	int coordinate_min_y;
	int coordinate_max_y;
	int pressure_min;
	int pressure_max;
	int area_max;
	bool pointer;
	bool touch_down;
	bool has_contact_count;
	bool has_pressure;
	bool has_area;
};

static unsigned hid_mt_field_application(hid_device*hid,hid_field*field){
	int index;
	if(!hid||!field||!field->maxusage||!hid->collection_count)return 0;
	index=(int)field->usages[0].collection_index;
	if(index<0||(unsigned)index>=hid->collection_count)return 0;
	while(index>=0&&hid->collections[index].type!=HID_COLLECTION_APPLICATION)
		index=hid->collections[index].parent_index;
	return index>=0?hid->collections[index].usage:0;
}

static int hid_mt_finger_collection(hid_device*hid,const hid_usage*usage){
	int index;
	if(!hid||!usage||(index=(int)usage->collection_index)<0||(unsigned)index>=hid->collection_count)return -1;
	while(index>=0){
		if(hid->collections[index].usage==HID_DG_FINGER)return index;
		index=hid->collections[index].parent_index;
	}
	return -1;
}

static uint32_t hid_mt_get_bits(const uint8_t*data,unsigned offset,unsigned size){
	uint32_t value=0;
	if(!data||size>32U)return 0;
	for(unsigned bit=0;bit<size;bit++)
		if(data[(offset+bit)/8U]&BIT((offset+bit)%8U))value|=BIT(bit);
	return value;
}

static int32_t hid_mt_signed_value(uint32_t value,unsigned size){
	if(size&&size<32U&&(value&BIT(size-1U)))value|=~0U<<size;
	return (int32_t)value;
}

static unsigned hid_mt_feature_contact_max(hid_device*hid,unsigned application){
	if(!hid||(!hid->ll_driver&&(!hid->interface||!hid->interface->udev||!hid->interface->udev->registered)))return 0;
	for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++){
		hid_report*report=hid->reports[HID_FEATURE_REPORT][id];
		uint8_t*buffer;
		size_t length,actual=0;
		int r;
		if(!report)continue;
		length=(report->size+7U)/8U+1U;
		if(length<2U||length>HID_MAX_BUFFER_SIZE+1U)continue;
		if(!(buffer=zalloc(length)))return 0;
		r=hid_raw_request(hid,id,buffer,length,HID_FEATURE_REPORT,true,&actual);
		if(r||actual<length){
			free(buffer);
			continue;
		}
		for(unsigned fi=0;fi<report->field_count;fi++){
			hid_field*field=report->fields[fi];
			if(hid_mt_field_application(hid,field)!=application)continue;
			for(unsigned ui=0;ui<field->report_count&&ui<field->maxusage;ui++)if(field->usages[ui].hid==HID_DG_CONTACTMAX){
				uint32_t raw=hid_mt_get_bits(buffer+1U,field->report_offset+ui*field->report_size,field->report_size);
				int32_t value=field->logical_minimum<0?hid_mt_signed_value(raw,field->report_size):(int32_t)raw;
				free(buffer);
				return value>0?(unsigned)value:0;
			}
		}
		free(buffer);
	}
	return 0;
}

static bool hid_mt_scan_application(
	hid_device*hid,unsigned application,
	unsigned*parallel,unsigned*collections,
	unsigned*descriptor_max,bool*has_count
){
	unsigned collection_ids[INPUT_MT_MAX_SLOTS];
	unsigned collection_count=0;
	bool has_id=false,has_x=false,has_y=false;
	*parallel=*collections=*descriptor_max=0,*has_count=false;
	for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++){
		hid_report*report=hid->reports[HID_INPUT_REPORT][id];
		if(!report)continue;
		for(unsigned fi=0;fi<report->field_count;fi++){
			hid_field*field=report->fields[fi];
			if(hid_mt_field_application(hid,field)!=application)continue;
			for(unsigned ui=0;ui<field->maxusage;ui++){
				hid_usage*usage=&field->usages[ui];
				int collection=hid_mt_finger_collection(hid,usage);
				if(usage->hid==HID_DG_CONTACTCOUNT)*has_count=true;
				if(collection<0)continue;
				if(usage->hid==HID_DG_CONTACTID)has_id=true;
				else if(usage->hid==HID_GD_X)has_x=true;
				else if(usage->hid==HID_GD_Y)has_y=true;
				else continue;
				*parallel=MAX(*parallel,field->report_count);
				bool known=false;
				for(unsigned i=0;i<collection_count;i++)if(collection_ids[i]==(unsigned)collection)known=true;
				if(!known&&collection_count<ARRAY_SIZE(collection_ids))collection_ids[collection_count++]=(unsigned)collection;
			}
		}
	}
	for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++){
		hid_report*report=hid->reports[HID_FEATURE_REPORT][id];
		if(!report)continue;
		for(unsigned fi=0;fi<report->field_count;fi++){
			hid_field*field=report->fields[fi];
			if(hid_mt_field_application(hid,field)!=application)continue;
			for(unsigned ui=0;ui<field->maxusage;ui++)if(field->usages[ui].hid==HID_DG_CONTACTMAX&&field->logical_maximum>0)
				*descriptor_max=MAX(*descriptor_max,(unsigned)field->logical_maximum);
		}
	}
	*collections=collection_count;
	return has_id&&has_x&&has_y;
}

static void hid_mt_scan_ranges(hid_device*hid,hid_mt_state*state){
	for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++){
		hid_report*report=hid->reports[HID_INPUT_REPORT][id];
		if(!report)continue;
		for(unsigned fi=0;fi<report->field_count;fi++){
			hid_field*field=report->fields[fi];
			if(hid_mt_field_application(hid,field)!=state->application)continue;
			for(unsigned ui=0;ui<field->maxusage;ui++){
				hid_usage*usage=&field->usages[ui];
				if(hid_mt_finger_collection(hid,usage)<0)continue;
				switch(usage->hid){
					case HID_GD_X:
						state->coordinate_min_x=field->logical_minimum;
						state->coordinate_max_x=field->logical_maximum;
						break;
					case HID_GD_Y:
						state->coordinate_min_y=field->logical_minimum;
						state->coordinate_max_y=field->logical_maximum;
						break;
					case HID_DG_TIPPRESSURE:
						state->has_pressure=true;
						state->pressure_min=field->logical_minimum;
						state->pressure_max=field->logical_maximum;
						break;
					case HID_DG_WIDTH:case HID_DG_HEIGHT:
						if(field->logical_maximum>0){
							state->has_area=true;
							state->area_max=MAX(state->area_max,field->logical_maximum);
						}
						break;
				}
			}
		}
	}
}

int hidinput_mt_setup(hid_device*hid,unsigned*application){
	hid_mt_state*state;
	unsigned parallel,collections,descriptor_max,feature_max,slots;
	bool has_count;
	if(unlikely(!hid||!application||hid->multitouch))return EINVAL;
	for(unsigned candidate_index=0;candidate_index<2U;candidate_index++){
		unsigned candidate=candidate_index?HID_DG_TOUCHPAD:HID_DG_TOUCHSCREEN;
		if(!hid_mt_scan_application(hid,candidate,&parallel,&collections,&descriptor_max,&has_count))continue;
		if(!(state=zalloc(sizeof(*state))))return ENOMEM;
		state->application=candidate,state->pointer=candidate==HID_DG_TOUCHPAD,state->has_contact_count=has_count;
		feature_max=hid_mt_feature_contact_max(hid,candidate);
		slots=feature_max?:descriptor_max;
		if(!slots)slots=MAX(parallel,collections);
		if(slots<=1U&&has_count)slots=HID_MT_DEFAULT_CONTACTS;
		state->slot_count=MIN(MAX(slots,1U),INPUT_MT_MAX_SLOTS);
		for(unsigned slot=0;slot<INPUT_MT_MAX_SLOTS;slot++)state->slot_contact_ids[slot]=-1;
		hid_mt_scan_ranges(hid,state);
		hid->multitouch=state,*application=candidate;
		return 0;
	}
	return ENODEV;
}

bool hidinput_mt_map_usage(hid_device*hid,hid_field*field,hid_usage*usage,unsigned application){
	hid_mt_state*state=hid?hid->multitouch:NULL;
	if(!state||!field||!usage||application!=state->application||hid_mt_finger_collection(hid,usage)<0)return false;
	usage->type=usage->code=0,usage->mapped=false;
	switch(usage->hid){
		case HID_GD_X:usage->type=EV_ABS,usage->code=ABS_MT_POSITION_X,usage->mapped=true;break;
		case HID_GD_Y:usage->type=EV_ABS,usage->code=ABS_MT_POSITION_Y,usage->mapped=true;break;
		case HID_DG_TIPPRESSURE:usage->type=EV_ABS,usage->code=ABS_MT_PRESSURE,usage->mapped=true;break;
		default:break;
	}
	return true;
}

bool hidinput_mt_usage_owned(hid_device*hid,hid_field*field,hid_usage*usage){
	hid_mt_state*state=hid?hid->multitouch:NULL;
	return state&&field&&usage&&hid_mt_field_application(hid,field)==state->application&&hid_mt_finger_collection(hid,usage)>=0;
}

int hidinput_mt_configure(hid_device*hid){
	hid_mt_state*state=hid?hid->multitouch:NULL;
	unsigned flags;
	int r;
	if(!state)return 0;
	flags=(state->pointer?INPUT_MT_POINTER:INPUT_MT_DIRECT)|INPUT_MT_DROP_UNUSED;
	if((r=input_set_capability(&hid->input,EV_KEY,BTN_TOUCH))!=0)return r;
	if(state->has_area&&(r=input_set_abs_params(&hid->input,ABS_MT_TOUCH_MAJOR,0,state->area_max,0,0,0))!=0)return r;
	if((r=input_mt_init_slots(&hid->input,state->slot_count,flags))!=0)return r;
	if(state->pointer){
		if((r=input_set_abs_params(&hid->input,ABS_X,state->coordinate_min_x,state->coordinate_max_x,0,0,0))!=0)return r;
		if((r=input_set_abs_params(&hid->input,ABS_Y,state->coordinate_min_y,state->coordinate_max_y,0,0,0))!=0)return r;
		if(state->has_pressure&&(r=input_set_abs_params(&hid->input,ABS_PRESSURE,state->pressure_min,state->pressure_max,0,0,0))!=0)return r;
	}
	return 0;
}

static hid_mt_contact*hid_mt_find_contact(
	hid_mt_contact*contacts,unsigned*count,
	unsigned collection,unsigned occurrence
){
	for(unsigned i=0;i<*count;i++)if(contacts[i].collection_index==collection&&contacts[i].occurrence==occurrence)return &contacts[i];
	if(*count>=INPUT_MT_MAX_SLOTS)return NULL;
	contacts[*count].collection_index=collection,contacts[*count].occurrence=occurrence;
	return &contacts[(*count)++];
}

static int hid_mt_contact_slot(hid_device*hid,int contact_id,bool active){
	hid_mt_state*state=hid->multitouch;
	for(unsigned slot=0;slot<state->slot_count;slot++)if((hid->input.mt_active&BIT(slot))&&state->slot_contact_ids[slot]==contact_id)
		return (int)slot;
	if(!active)return -1;
	for(unsigned slot=0;slot<state->slot_count;slot++)if(!(hid->input.mt_active&BIT(slot))&&!(hid->input.mt_seen&BIT(slot))){
		state->slot_contact_ids[slot]=contact_id;
		return (int)slot;
	}
	return -1;
}

static void hid_mt_report_contact(hid_device*hid,const hid_mt_contact*contact){
	hid_mt_state*state=hid->multitouch;
	bool active;
	unsigned tool=MT_TOOL_FINGER;
	int slot;
	if(!(contact->present&HID_MT_HAVE_ID)||contact->id<0)return;
	if(contact->present&HID_MT_HAVE_TIP)active=contact->tip!=0;
	else if(contact->present&HID_MT_HAVE_IN_RANGE)active=contact->in_range!=0;
	else active=true;
	if((contact->present&HID_MT_HAVE_CONFIDENCE)&&!contact->confidence)tool=MT_TOOL_PALM;
	if((slot=hid_mt_contact_slot(hid,contact->id,active))<0)return;
	input_mt_slot(&hid->input,(unsigned)slot);
	input_mt_report_slot_state(&hid->input,tool,active);
	if(!active){
		state->slot_contact_ids[slot]=-1;
		return;
	}
	if(contact->present&HID_MT_HAVE_X)input_report_abs(&hid->input,ABS_MT_POSITION_X,contact->x);
	if(contact->present&HID_MT_HAVE_Y)input_report_abs(&hid->input,ABS_MT_POSITION_Y,contact->y);
	if(contact->present&HID_MT_HAVE_PRESSURE)input_report_abs(&hid->input,ABS_MT_PRESSURE,contact->pressure);
	if(contact->present&(HID_MT_HAVE_WIDTH|HID_MT_HAVE_HEIGHT)){
		int width=contact->present&HID_MT_HAVE_WIDTH?contact->width:contact->height;
		int height=contact->present&HID_MT_HAVE_HEIGHT?contact->height:width;
		input_report_abs(&hid->input,ABS_MT_TOUCH_MAJOR,MAX(width,height));
	}
}

static void hid_mt_report_pointer(hid_device*hid){
	hid_mt_state*state=hid->multitouch;
	unsigned active=hid->input.mt_active;
	bool down=active!=0;
	if(state->touch_down!=down){
		input_report_key(&hid->input,BTN_TOUCH,down);
		state->touch_down=down;
	}
	if(!state->pointer||!active)return;
	for(unsigned slot=0;slot<state->slot_count;slot++)if(active&BIT(slot)){
		input_report_abs(&hid->input,ABS_X,hid->input.mt_values[slot][ABS_MT_POSITION_X-INPUT_MT_VALUE_MIN]);
		input_report_abs(&hid->input,ABS_Y,hid->input.mt_values[slot][ABS_MT_POSITION_Y-INPUT_MT_VALUE_MIN]);
		if(state->has_pressure)
			input_report_abs(&hid->input,ABS_PRESSURE,hid->input.mt_values[slot][ABS_MT_PRESSURE-INPUT_MT_VALUE_MIN]);
		break;
	}
}

static void hid_mt_finish_frame(hid_device*hid){
	hid_mt_state*state=hid->multitouch;
	input_mt_sync_frame(&hid->input);
	for(unsigned slot=0;slot<state->slot_count;slot++)if(!(hid->input.mt_active&BIT(slot)))state->slot_contact_ids[slot]=-1;
	hid_mt_report_pointer(hid);
	state->received_contacts=state->expected_contacts=0;
}

static void hid_mt_collect_usage(hid_mt_contact*contact,uint32_t usage,int32_t value){
	switch(usage){
		case HID_DG_CONTACTID:contact->id=value,contact->present|=HID_MT_HAVE_ID;break;
		case HID_DG_TOUCH:case HID_DG_TIPSWITCH:case HID_DG_TIPSWITCH2:
			contact->tip=value,contact->present|=HID_MT_HAVE_TIP;
			break;
		case HID_DG_INRANGE:contact->in_range=value,contact->present|=HID_MT_HAVE_IN_RANGE;break;
		case HID_DG_CONFIDENCE:contact->confidence=value,contact->present|=HID_MT_HAVE_CONFIDENCE;break;
		case HID_GD_X:contact->x=value,contact->present|=HID_MT_HAVE_X;break;
		case HID_GD_Y:contact->y=value,contact->present|=HID_MT_HAVE_Y;break;
		case HID_DG_TIPPRESSURE:contact->pressure=value,contact->present|=HID_MT_HAVE_PRESSURE;break;
		case HID_DG_WIDTH:contact->width=value,contact->present|=HID_MT_HAVE_WIDTH;break;
		case HID_DG_HEIGHT:contact->height=value,contact->present|=HID_MT_HAVE_HEIGHT;break;
	}
}

unsigned hidinput_mt_report(hid_device*hid,hid_report*report){
	hid_mt_state*state=hid?hid->multitouch:NULL;
	hid_mt_contact contacts[INPUT_MT_MAX_SLOTS]={0};
	unsigned contact_count=0;
	int reported_count=-1;
	bool owned=false;
	if(!state||!report)return HID_MT_REPORT_NONE;
	for(unsigned fi=0;fi<report->field_count;fi++){
		hid_field*field=report->fields[fi];
		if(hid_mt_field_application(hid,field)!=state->application)continue;
		for(unsigned ui=0;ui<field->report_count&&ui<field->maxusage;ui++){
			hid_usage*usage=&field->usages[ui];
			int collection=hid_mt_finger_collection(hid,usage);
			if(usage->hid==HID_DG_CONTACTCOUNT){
				reported_count=field->new_value[ui];
				continue;
			}
			if(collection<0)continue;
			owned=true;
			hid_mt_contact*contact=hid_mt_find_contact(contacts,&contact_count,(unsigned)collection,ui);
			if(contact)hid_mt_collect_usage(contact,usage->hid,field->new_value[ui]);
		}
	}
	if(!owned)return HID_MT_REPORT_NONE;
	if(reported_count>0){
		if(state->received_contacts){
			hid_mt_finish_frame(hid);
			input_sync(&hid->input);
		}
		state->expected_contacts=MIN((unsigned)reported_count,state->slot_count);
	}else if(reported_count==0&&!state->received_contacts){
		state->expected_contacts=0;
		hid_mt_finish_frame(hid);
		return HID_MT_REPORT_COMPLETE;
	}else if(reported_count<0){
		state->expected_contacts=MIN(contact_count,state->slot_count);
		state->received_contacts=0;
	}
	unsigned remaining=state->expected_contacts>state->received_contacts?
		state->expected_contacts-state->received_contacts:0;
	unsigned process=reported_count<0?MIN(contact_count,state->slot_count):MIN(contact_count,remaining);
	for(unsigned i=0;i<process;i++)hid_mt_report_contact(hid,&contacts[i]);
	state->received_contacts+=process;
	if(state->received_contacts<state->expected_contacts)return HID_MT_REPORT_PENDING;
	hid_mt_finish_frame(hid);
	return HID_MT_REPORT_COMPLETE;
}

void hidinput_mt_release(hid_device*hid){
	if(!hid)return;
	free(hid->multitouch);
	hid->multitouch=NULL;
}
