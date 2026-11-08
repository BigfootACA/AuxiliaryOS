/* SPDX-License-Identifier: GPL-2.0-or-later */
/* HID report parser adapted from Linux drivers/hid/hid-core.c. */

#define TAG "hid-core"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include"hid.h"

#define HID_COLLECTION_STACK_SIZE 16U
#define HID_GLOBAL_STACK_SIZE     4U
#define HID_MAX_FIELDS            64U

typedef struct hid_global_state{
	uint32_t usage_page;
	int32_t logical_minimum;
	int32_t logical_maximum;
	int32_t physical_minimum;
	int32_t physical_maximum;
	uint32_t unit;
	int32_t unit_exponent;
	unsigned report_size;
	unsigned report_count;
	unsigned report_id;
}hid_global_state;

typedef struct hid_local_state{
	uint32_t usages[HID_MAX_USAGES];
	uint8_t usage_sizes[HID_MAX_USAGES];
	unsigned collection_indexes[HID_MAX_USAGES];
	unsigned usage_count;
	uint32_t usage_minimum;
	bool has_usage_minimum;
	unsigned delimiter_depth;
	unsigned delimiter_branch;
}hid_local_state;

typedef struct hid_parser{
	hid_device*device;
	hid_global_state global;
	hid_global_state global_stack[HID_GLOBAL_STACK_SIZE];
	unsigned global_stack_count;
	hid_local_state local;
	unsigned collection_stack[HID_COLLECTION_STACK_SIZE];
	unsigned collection_stack_count;
}hid_parser;

static uint32_t item_unsigned(const uint8_t*data,unsigned size){
	uint32_t value=0;
	for(unsigned i=0;i<size;i++)value|=(uint32_t)data[i]<<(i*8U);
	return value;
}

static int32_t item_signed(const uint8_t*data,unsigned size){
	uint32_t value=item_unsigned(data,size);
	if(size&&size<4U&&(value&BIT(size*8U-1U)))value|=~0U<<(size*8U);
	return (int32_t)value;
}

static void hid_local_reset(hid_local_state*local){
	if(local)memzero(local,sizeof(*local));
}

static void hid_complete_usage(hid_parser*parser,unsigned index){
	parser->local.usages[index]&=0xffffU;
	parser->local.usages[index]|=(parser->global.usage_page&0xffffU)<<16;
}

static int hid_add_usage(hid_parser*parser,uint32_t usage,unsigned size){
	unsigned index;
	if(unlikely(!parser||parser->local.usage_count>=HID_MAX_USAGES))return E2BIG;
	index=parser->local.usage_count++;
	parser->local.usages[index]=usage;
	parser->local.usage_sizes[index]=(uint8_t)size;
	parser->local.collection_indexes[index]=parser->collection_stack_count?
		parser->collection_stack[parser->collection_stack_count-1U]:0;
	if(size<=2U)hid_complete_usage(parser,index);
	return 0;
}

static void hid_concatenate_last_usage_page(hid_parser*parser){
	uint32_t page;
	if(!parser||!parser->local.usage_count)return;
	page=parser->global.usage_page&0xffffU;
	for(unsigned i=parser->local.usage_count;i>0;i--){
		unsigned index=i-1U;
		if(parser->local.usage_sizes[index]>2U)continue;
		if((parser->local.usages[index]>>16)==page)break;
		hid_complete_usage(parser,index);
	}
}

static hid_report*hid_register_report(hid_device*hid,unsigned type,unsigned id){
	hid_report*report;
	if(!hid||type>HID_FEATURE_REPORT||id>=HID_MAX_REPORT_IDS)return NULL;
	if((report=hid->reports[type][id]))return report;
	if(!(report=zalloc(sizeof(*report))))return NULL;
	report->device=hid,report->id=(uint8_t)id,report->type=(uint8_t)type;
	hid->reports[type][id]=report;
	if(id)hid->numbered[type]=true;
	return report;
}

static int hid_add_collection(hid_parser*parser,unsigned type,uint32_t usage){
	hid_collection*collections;
	hid_collection*collection;
	if(unlikely(!parser||parser->collection_stack_count>=HID_COLLECTION_STACK_SIZE))return E2BIG;
	if(parser->device->collection_count==parser->device->collection_capacity){
		unsigned capacity=parser->device->collection_capacity?:HID_COLLECTION_STACK_SIZE;
		while(capacity<=parser->device->collection_count)capacity*=2U;
		collections=realloc(
			parser->device->collections,capacity*sizeof(*collections)
		);
		if(!collections)return ENOMEM;
		parser->device->collections=collections;
		parser->device->collection_capacity=capacity;
	}
	collection=&parser->device->collections[parser->device->collection_count];
	collection->usage=usage,collection->type=type;
	collection->parent_index=parser->collection_stack_count?
		(int)parser->collection_stack[parser->collection_stack_count-1U]:-1;
	parser->collection_stack[parser->collection_stack_count++]=parser->device->collection_count++;
	return 0;
}

static int hid_add_field(hid_parser*parser,unsigned type,unsigned flags){
	hid_report*report;
	hid_field*field;
	size_t bits;
	unsigned count,usage_count;
	if(
		!parser||parser->global.report_size>HID_MAX_REPORT_SIZE||!parser->global.report_count||
		parser->global.report_count>HID_MAX_REPORT_COUNT
	)return EINVAL;
	report=hid_register_report(parser->device,type,parser->global.report_id);
	if(!report)return ENOMEM;
	if(parser->global.logical_minimum==INT32_MIN||
		(parser->global.logical_minimum<0&&parser->global.logical_maximum<parser->global.logical_minimum)||
		(parser->global.logical_minimum>=0&&(uint32_t)parser->global.logical_maximum<(uint32_t)parser->global.logical_minimum))return EINVAL;
	bits=(size_t)parser->global.report_size*parser->global.report_count;
	if(bits>UINT_MAX||report->size>UINT_MAX-(unsigned)bits)return EOVERFLOW;
	if(report->size+bits>HID_MAX_BUFFER_SIZE*8U)return E2BIG;
	field=NULL;
	usage_count=parser->local.usage_count;
	if(usage_count){
		count=MAX(usage_count,parser->global.report_count);
		if(count>HID_MAX_USAGES)return E2BIG;
		if(report->field_count==report->field_capacity){
			unsigned capacity=report->field_capacity?:4U;
			hid_field**fields;
			while(capacity<=report->field_count)capacity*=2U;
			fields=realloc(report->fields,capacity*sizeof(*fields));
			if(!fields)return ENOMEM;
			report->fields=fields,report->field_capacity=capacity;
		}
		field=zalloc(sizeof(*field));
		if(!field)return ENOMEM;
		field->usages=zalloc(count*sizeof(*field->usages));
		field->value=zalloc(parser->global.report_count*sizeof(*field->value));
		field->new_value=zalloc(parser->global.report_count*sizeof(*field->new_value));
		if(!field->usages||!field->value||!field->new_value){
			free(field->usages),free(field->value),free(field->new_value),free(field);
			return ENOMEM;
		}
		field->report=report,field->maxusage=count;
		field->report_offset=report->size,field->report_size=parser->global.report_size;
		field->report_count=parser->global.report_count;
		field->logical_minimum=parser->global.logical_minimum;
		field->logical_maximum=parser->global.logical_maximum;
		field->physical_minimum=parser->global.physical_minimum;
		field->physical_maximum=parser->global.physical_maximum;
		field->flags=flags;
		for(unsigned i=0;i<count;i++){
			if(i<parser->local.usage_count)field->usages[i].hid=parser->local.usages[i];
			else if(parser->local.usage_count)field->usages[i].hid=parser->local.usages[parser->local.usage_count-1U];
			field->usages[i].collection_index=i<parser->local.usage_count?
				parser->local.collection_indexes[i]:parser->local.collection_indexes[parser->local.usage_count-1U];
		}
		report->fields[report->field_count++]=field;
	}
	report->size+=parser->global.report_size*parser->global.report_count;
	return 0;
}

static int hid_global_item(hid_parser*parser,unsigned tag,const uint8_t*data,unsigned size){
	uint32_t value;
	if(!parser||!data)return EINVAL;
	value=item_unsigned(data,size);
	switch(tag){
		case HID_GLOBAL_ITEM_TAG_USAGE_PAGE:parser->global.usage_page=value&0xffffU;break;
		case HID_GLOBAL_ITEM_TAG_LOGICAL_MINIMUM:
			parser->global.logical_minimum=item_signed(data,size);
			if(parser->global.logical_minimum==INT32_MIN)return EINVAL;
			break;
		case HID_GLOBAL_ITEM_TAG_LOGICAL_MAXIMUM:
			parser->global.logical_maximum=parser->global.logical_minimum<0?item_signed(data,size):(int32_t)value;
			break;
		case HID_GLOBAL_ITEM_TAG_PHYSICAL_MINIMUM:parser->global.physical_minimum=item_signed(data,size);break;
		case HID_GLOBAL_ITEM_TAG_PHYSICAL_MAXIMUM:
			parser->global.physical_maximum=parser->global.physical_minimum<0?item_signed(data,size):(int32_t)value;
			break;
		case HID_GLOBAL_ITEM_TAG_UNIT_EXPONENT:
			parser->global.unit_exponent=item_signed(data,size);
			if(!(parser->global.unit_exponent&~0xf)&&parser->global.unit_exponent&8)
				parser->global.unit_exponent|=~0xf;
			break;
		case HID_GLOBAL_ITEM_TAG_UNIT:parser->global.unit=value;break;
		case HID_GLOBAL_ITEM_TAG_REPORT_SIZE:parser->global.report_size=value;break;
		case HID_GLOBAL_ITEM_TAG_REPORT_ID:
			if(!value||value>=HID_MAX_REPORT_IDS)return EINVAL;
			parser->global.report_id=value;
			break;
		case HID_GLOBAL_ITEM_TAG_REPORT_COUNT:parser->global.report_count=value;break;
		case HID_GLOBAL_ITEM_TAG_PUSH:
			if(parser->global_stack_count>=HID_GLOBAL_STACK_SIZE)return E2BIG;
			parser->global_stack[parser->global_stack_count++]=parser->global;
			break;
		case HID_GLOBAL_ITEM_TAG_POP:
			if(!parser->global_stack_count)return EINVAL;
			parser->global=parser->global_stack[--parser->global_stack_count];
			break;
		default:return EINVAL;
	}
	return 0;
}

static int hid_local_item(hid_parser*parser,unsigned tag,const uint8_t*data,unsigned size){
	uint32_t value;
	int r;
	if(!parser||!data)return EINVAL;
	value=item_unsigned(data,size);
	switch(tag){
		case HID_LOCAL_ITEM_TAG_USAGE:
			if(parser->local.delimiter_branch>1U)break;
			return hid_add_usage(parser,value,size);
		case HID_LOCAL_ITEM_TAG_USAGE_MINIMUM:
			if(parser->local.delimiter_branch>1U)break;
			parser->local.usage_minimum=value,parser->local.has_usage_minimum=true;
			break;
		case HID_LOCAL_ITEM_TAG_USAGE_MAXIMUM:
			if(parser->local.delimiter_branch>1U)break;
			if(!parser->local.has_usage_minimum||value<parser->local.usage_minimum)return EINVAL;
			if(value-parser->local.usage_minimum>=HID_MAX_USAGES-parser->local.usage_count)return E2BIG;
			for(uint32_t usage=parser->local.usage_minimum;;usage++){
				if((r=hid_add_usage(parser,usage,size))!=0)return r;
				if(usage==value)break;
			}
			break;
		case HID_LOCAL_ITEM_TAG_DELIMITER:
			if(value){
				if(parser->local.delimiter_depth)return EINVAL;
				parser->local.delimiter_depth++,parser->local.delimiter_branch++;
			}else{
				if(!parser->local.delimiter_depth)return EINVAL;
				parser->local.delimiter_depth--;
			}
			break;
		default:break;
	}
	return 0;
}

static int hid_main_item(hid_parser*parser,unsigned tag,const uint8_t*data,unsigned size){
	uint32_t flags;
	int r=0;
	if(!parser)return EINVAL;
	hid_concatenate_last_usage_page(parser);
	flags=size?item_unsigned(data,size):0;
	switch(tag){
		case HID_MAIN_ITEM_TAG_INPUT:r=hid_add_field(parser,HID_INPUT_REPORT,flags);break;
		case HID_MAIN_ITEM_TAG_OUTPUT:r=hid_add_field(parser,HID_OUTPUT_REPORT,flags);break;
		case HID_MAIN_ITEM_TAG_FEATURE:r=hid_add_field(parser,HID_FEATURE_REPORT,flags);break;
		case HID_MAIN_ITEM_TAG_COLLECTION:
			r=hid_add_collection(parser,size?item_unsigned(data,size):0,
				parser->local.usage_count?parser->local.usages[0]:0);
			break;
		case HID_MAIN_ITEM_TAG_END_COLLECTION:
			if(!parser->collection_stack_count)return EINVAL;
			parser->collection_stack_count--;
			break;
		default:break;
	}
	hid_local_reset(&parser->local);
	return r;
}

int hid_parse_report(hid_device*hid,const uint8_t*data,size_t length){
	hid_parser*parser;
	size_t offset=0;
	int r=0;
	if(unlikely(!hid||!data||!length||length>HID_MAX_DESCRIPTOR_SIZE))return EINVAL;
	if(!(parser=zalloc(sizeof(*parser))))return ENOMEM;
	parser->device=hid;
	parser->global.report_count=1U;
	while(offset<length){
		uint8_t prefix=data[offset++];
		unsigned size,type,tag;
		if(prefix==0xfeU){
			r=EINVAL;
			goto fail;
		}
		size=prefix&3U,size=size==3U?4U:size;
		type=(prefix>>2U)&3U,tag=prefix>>4U;
		if(offset+size>length){
			r=EINVAL;
			goto fail;
		}
		switch(type){
			case HID_ITEM_TYPE_MAIN:r=hid_main_item(parser,tag,data+offset,size);break;
			case HID_ITEM_TYPE_GLOBAL:r=hid_global_item(parser,tag,data+offset,size);break;
			case HID_ITEM_TYPE_LOCAL:r=hid_local_item(parser,tag,data+offset,size);break;
			default:r=0;break;
		}
		if(r)goto fail;
		offset+=size;
	}
	if(parser->collection_stack_count||parser->global_stack_count||parser->local.delimiter_depth){
		r=EINVAL;
		goto fail;
	}
	free(hid->report_descriptor);
	hid->report_descriptor=malloc(length);
	if(!hid->report_descriptor){
		r=ENOMEM;
		goto fail;
	}
	memcpy(hid->report_descriptor,data,length),hid->report_descriptor_length=length;
	free(parser);
	return 0;
	fail:
	free(parser);
	return r;
}

void hid_release_reports(hid_device*hid){
	if(!hid)return;
	for(unsigned type=0;type<3U;type++)for(unsigned id=0;id<HID_MAX_REPORT_IDS;id++){
		hid_report*report=hid->reports[type][id];
		if(!report)continue;
		for(unsigned field_index=0;field_index<report->field_count;field_index++){
			hid_field*field=report->fields[field_index];
			if(field)free(field->usages),free(field->value),free(field->new_value),free(field);
		}
		free(report->fields),free(report),hid->reports[type][id]=NULL;
	}
	free(hid->collections),hid->collections=NULL, hid->collection_count=hid->collection_capacity=0;
	free(hid->report_descriptor),hid->report_descriptor=NULL, hid->report_descriptor_length=0;
}
