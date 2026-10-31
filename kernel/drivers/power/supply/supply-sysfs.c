/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * /sys/class/power_supply/<name>/ as Linux lays it out: one file per property,
 * writable where the driver allows it, plus type and uevent. Values are read
 * from the driver on access.
 */

#define TAG "power-supply"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/sysfs.h>
#include<kernel/power/power_supply.h>
#include"supply-private.h"

#define POWER_SUPPLY_SYSFS_ROOT "/class/power_supply/"
#define POWER_SUPPLY_SYSFS_VALUE_MAX 64U
#define POWER_SUPPLY_SYSFS_UEVENT_MAX 4096U

/* Files that are not a property of the descriptor. */
enum{
	POWER_SUPPLY_SYSFS_TYPE=-1,
	POWER_SUPPLY_SYSFS_UEVENT=-2,
};

struct power_supply_sysfs_file{
	sysfs_attribute attribute;
	power_supply*psy;
	int property;
	char path[];
};

const char*const power_supply_property_names[]={
	[POWER_SUPPLY_PROP_STATUS]="status",
	[POWER_SUPPLY_PROP_INPUT_SUSPEND]="input_suspend",
	[POWER_SUPPLY_PROP_CHARGE_TYPE]="charge_type",
	[POWER_SUPPLY_PROP_HEALTH]="health",
	[POWER_SUPPLY_PROP_PRESENT]="present",
	[POWER_SUPPLY_PROP_ONLINE]="online",
	[POWER_SUPPLY_PROP_TECHNOLOGY]="technology",
	[POWER_SUPPLY_PROP_CYCLE_COUNT]="cycle_count",
	[POWER_SUPPLY_PROP_VOLTAGE_MAX]="voltage_max",
	[POWER_SUPPLY_PROP_VOLTAGE_MIN]="voltage_min",
	[POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN]="voltage_max_design",
	[POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN]="voltage_min_design",
	[POWER_SUPPLY_PROP_VOLTAGE_OCV]="voltage_ocv",
	[POWER_SUPPLY_PROP_VOLTAGE_NOW]="voltage_now",
	[POWER_SUPPLY_PROP_VOLTAGE_AVG]="voltage_avg",
	[POWER_SUPPLY_PROP_CURRENT_MAX]="current_max",
	[POWER_SUPPLY_PROP_CURRENT_NOW]="current_now",
	[POWER_SUPPLY_PROP_CURRENT_AVG]="current_avg",
	[POWER_SUPPLY_PROP_POWER_NOW]="power_now",
	[POWER_SUPPLY_PROP_POWER_AVG]="power_avg",
	[POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN]="charge_full_design",
	[POWER_SUPPLY_PROP_CHARGE_EMPTY_DESIGN]="charge_empty_design",
	[POWER_SUPPLY_PROP_CHARGE_FULL]="charge_full",
	[POWER_SUPPLY_PROP_CHARGE_EMPTY]="charge_empty",
	[POWER_SUPPLY_PROP_CHARGE_NOW]="charge_now",
	[POWER_SUPPLY_PROP_CHARGE_COUNTER]="charge_counter",
	[POWER_SUPPLY_PROP_CAPACITY]="capacity",
	[POWER_SUPPLY_PROP_CAPACITY_LEVEL]="capacity_level",
	[POWER_SUPPLY_PROP_TEMP]="temp",
	[POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW]="time_to_empty_now",
	[POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG]="time_to_empty_avg",
	[POWER_SUPPLY_PROP_TIME_TO_FULL_NOW]="time_to_full_now",
	[POWER_SUPPLY_PROP_TIME_TO_FULL_AVG]="time_to_full_avg",
	[POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN]="energy_full_design",
	[POWER_SUPPLY_PROP_ENERGY_FULL]="energy_full",
	[POWER_SUPPLY_PROP_ENERGY_EMPTY]="energy_empty",
	[POWER_SUPPLY_PROP_ENERGY_NOW]="energy_now",
	[POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT]="constant_charge_current",
	[POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX]="constant_charge_current_max",
	[POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE]="constant_charge_voltage",
	[POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX]="constant_charge_voltage_max",
	[POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT]="input_current_limit",
	[POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT]="input_voltage_limit",
	[POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT]="charge_term_current",
	[POWER_SUPPLY_PROP_USB_TYPE]="usb_type",
	[POWER_SUPPLY_PROP_MANUFACTURER]="manufacturer",
	[POWER_SUPPLY_PROP_MODEL_NAME]="model_name",
	[POWER_SUPPLY_PROP_SERIAL_NUMBER]="serial_number",
	[POWER_SUPPLY_PROP_INTERNAL_RESISTANCE]="internal_resistance",
	[POWER_SUPPLY_PROP_STATE_OF_HEALTH]="state_of_health",
	[POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD]="charge_control_start_threshold",
	[POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD]="charge_control_end_threshold",
	[POWER_SUPPLY_PROP_MANUFACTURE_YEAR]="manufacture_year",
	[POWER_SUPPLY_PROP_MANUFACTURE_MONTH]="manufacture_month",
	[POWER_SUPPLY_PROP_MANUFACTURE_DAY]="manufacture_day",
};
const size_t power_supply_property_names_count=ARRAY_SIZE(power_supply_property_names);

const char*const power_supply_type_text[]={
	[POWER_SUPPLY_TYPE_UNKNOWN]="Unknown",
	[POWER_SUPPLY_TYPE_BATTERY]="Battery",
	[POWER_SUPPLY_TYPE_UPS]="UPS",
	[POWER_SUPPLY_TYPE_MAINS]="Mains",
	[POWER_SUPPLY_TYPE_USB]="USB",
	[POWER_SUPPLY_TYPE_USB_DCP]="USB_DCP",
	[POWER_SUPPLY_TYPE_USB_CDP]="USB_CDP",
	[POWER_SUPPLY_TYPE_USB_ACA]="USB_ACA",
	[POWER_SUPPLY_TYPE_USB_TYPE_C]="USB_C",
	[POWER_SUPPLY_TYPE_USB_PD]="USB_PD",
	[POWER_SUPPLY_TYPE_USB_PD_DRP]="USB_PD_DRP",
	[POWER_SUPPLY_TYPE_APPLE_BRICK_ID]="BrickID",
	[POWER_SUPPLY_TYPE_WIRELESS]="Wireless",
};
const size_t power_supply_type_text_count=ARRAY_SIZE(power_supply_type_text);

const char*const power_supply_status_text[]={
	[POWER_SUPPLY_STATUS_UNKNOWN]="Unknown",
	[POWER_SUPPLY_STATUS_CHARGING]="Charging",
	[POWER_SUPPLY_STATUS_DISCHARGING]="Discharging",
	[POWER_SUPPLY_STATUS_NOT_CHARGING]="Not charging",
	[POWER_SUPPLY_STATUS_FULL]="Full",
};
const size_t power_supply_status_text_count=ARRAY_SIZE(power_supply_status_text);

const char*const power_supply_charge_type_text[]={
	[POWER_SUPPLY_CHARGE_TYPE_UNKNOWN]="Unknown",
	[POWER_SUPPLY_CHARGE_TYPE_NONE]="N/A",
	[POWER_SUPPLY_CHARGE_TYPE_TRICKLE]="Trickle",
	[POWER_SUPPLY_CHARGE_TYPE_FAST]="Fast",
	[POWER_SUPPLY_CHARGE_TYPE_STANDARD]="Standard",
	[POWER_SUPPLY_CHARGE_TYPE_ADAPTIVE]="Adaptive",
	[POWER_SUPPLY_CHARGE_TYPE_CUSTOM]="Custom",
	[POWER_SUPPLY_CHARGE_TYPE_LONGLIFE]="Long Life",
};
const size_t power_supply_charge_type_text_count=ARRAY_SIZE(power_supply_charge_type_text);

const char*const power_supply_health_text[]={
	[POWER_SUPPLY_HEALTH_UNKNOWN]="Unknown",
	[POWER_SUPPLY_HEALTH_GOOD]="Good",
	[POWER_SUPPLY_HEALTH_OVERHEAT]="Overheat",
	[POWER_SUPPLY_HEALTH_DEAD]="Dead",
	[POWER_SUPPLY_HEALTH_OVERVOLTAGE]="Over voltage",
	[POWER_SUPPLY_HEALTH_UNSPEC_FAILURE]="Unspecified failure",
	[POWER_SUPPLY_HEALTH_COLD]="Cold",
	[POWER_SUPPLY_HEALTH_WATCHDOG_TIMER_EXPIRE]="Watchdog timer expire",
	[POWER_SUPPLY_HEALTH_SAFETY_TIMER_EXPIRE]="Safety timer expire",
	[POWER_SUPPLY_HEALTH_OVERCURRENT]="Over current",
	[POWER_SUPPLY_HEALTH_CALIBRATION_REQUIRED]="Calibration required",
	[POWER_SUPPLY_HEALTH_WARM]="Warm",
	[POWER_SUPPLY_HEALTH_COOL]="Cool",
	[POWER_SUPPLY_HEALTH_HOT]="Hot",
};
const size_t power_supply_health_text_count=ARRAY_SIZE(power_supply_health_text);

const char*const power_supply_technology_text[]={
	[POWER_SUPPLY_TECHNOLOGY_UNKNOWN]="Unknown",
	[POWER_SUPPLY_TECHNOLOGY_NiMH]="NiMH",
	[POWER_SUPPLY_TECHNOLOGY_LION]="Li-ion",
	[POWER_SUPPLY_TECHNOLOGY_LIPO]="Li-poly",
	[POWER_SUPPLY_TECHNOLOGY_LiFe]="LiFe",
	[POWER_SUPPLY_TECHNOLOGY_NiCd]="NiCd",
	[POWER_SUPPLY_TECHNOLOGY_LiMn]="LiMn",
};
const size_t power_supply_technology_text_count=ARRAY_SIZE(power_supply_technology_text);

const char*const power_supply_capacity_level_text[]={
	[POWER_SUPPLY_CAPACITY_LEVEL_UNKNOWN]="Unknown",
	[POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL]="Critical",
	[POWER_SUPPLY_CAPACITY_LEVEL_LOW]="Low",
	[POWER_SUPPLY_CAPACITY_LEVEL_NORMAL]="Normal",
	[POWER_SUPPLY_CAPACITY_LEVEL_HIGH]="High",
	[POWER_SUPPLY_CAPACITY_LEVEL_FULL]="Full",
};
const size_t power_supply_capacity_level_text_count=ARRAY_SIZE(power_supply_capacity_level_text);

const char*const power_supply_usb_type_text[]={
	[POWER_SUPPLY_USB_TYPE_UNKNOWN]="Unknown",
	[POWER_SUPPLY_USB_TYPE_SDP]="SDP",
	[POWER_SUPPLY_USB_TYPE_DCP]="DCP",
	[POWER_SUPPLY_USB_TYPE_CDP]="CDP",
	[POWER_SUPPLY_USB_TYPE_ACA]="ACA",
	[POWER_SUPPLY_USB_TYPE_C]="C",
	[POWER_SUPPLY_USB_TYPE_PD]="PD",
	[POWER_SUPPLY_USB_TYPE_PD_DRP]="PD_DRP",
	[POWER_SUPPLY_USB_TYPE_PD_PPS]="PD_PPS",
	[POWER_SUPPLY_USB_TYPE_APPLE_BRICK_ID]="BrickID",
};
const size_t power_supply_usb_type_text_count=ARRAY_SIZE(power_supply_usb_type_text);

static const char*power_supply_text(const char*const*table,size_t count,int value){
	return value>=0&&(size_t)value<count&&table[value]?table[value]:"Unknown";
}

/* The property's value as Linux prints it, without the newline. */
static int power_supply_sysfs_value(
	power_supply*psy,enum power_supply_property property,char*out,size_t size
){
	union power_supply_propval value={0};
	const char*text=NULL;
	int r,length;
	if((r=power_supply_get_property(psy,property,&value))!=0)return r;
	switch(property){
		case POWER_SUPPLY_PROP_STATUS:
			text=power_supply_text(power_supply_status_text,ARRAY_SIZE(power_supply_status_text),value.intval);
		break;
		case POWER_SUPPLY_PROP_CHARGE_TYPE:
			text=power_supply_text(power_supply_charge_type_text,ARRAY_SIZE(power_supply_charge_type_text),value.intval);
		break;
		case POWER_SUPPLY_PROP_HEALTH:
			text=power_supply_text(power_supply_health_text,ARRAY_SIZE(power_supply_health_text),value.intval);
		break;
		case POWER_SUPPLY_PROP_TECHNOLOGY:
			text=power_supply_text(power_supply_technology_text,ARRAY_SIZE(power_supply_technology_text),value.intval);
		break;
		case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
			text=power_supply_text(
				power_supply_capacity_level_text,ARRAY_SIZE(power_supply_capacity_level_text),value.intval
			);
		break;
		case POWER_SUPPLY_PROP_USB_TYPE:
			text=power_supply_text(power_supply_usb_type_text,ARRAY_SIZE(power_supply_usb_type_text),value.intval);
		break;
		case POWER_SUPPLY_PROP_MANUFACTURER:
		case POWER_SUPPLY_PROP_MODEL_NAME:
		case POWER_SUPPLY_PROP_SERIAL_NUMBER:
			text=value.strval?value.strval:"";
		break;
		default:break;
	}
	length=text?snprintf(out,size,"%s",text):snprintf(out,size,"%d",value.intval);
	if(length<0)return EIO;
	return (size_t)length<size?0:EOVERFLOW;
}

/* Every readable property as POWER_SUPPLY_<NAME>=value lines, like the Linux uevent file. */
static int power_supply_sysfs_uevent(power_supply*psy,char*out,size_t size,size_t*used){
	const power_supply_desc*desc=psy->desc;
	size_t at=0;
	int length=snprintf(out,size,"POWER_SUPPLY_NAME=%s\nPOWER_SUPPLY_TYPE=%s\n",desc->name,
		power_supply_text(power_supply_type_text,ARRAY_SIZE(power_supply_type_text),(int)desc->type));
	if(length<0||(size_t)length>=size)return EOVERFLOW;
	at=(size_t)length;
	for(size_t index=0;index<desc->num_properties;index++){
		enum power_supply_property property=desc->properties[index];
		char value[POWER_SUPPLY_SYSFS_VALUE_MAX];
		const char*name;
		if((size_t)property>=ARRAY_SIZE(power_supply_property_names))continue;
		if(!(name=power_supply_property_names[property]))continue;
		/* A property the hardware cannot answer right now is left out, as Linux does. */
		if(power_supply_sysfs_value(psy,property,value,sizeof(value))!=0)continue;
		length=snprintf(out+at,size-at,"POWER_SUPPLY_");
		if(length<0||(size_t)length>=size-at)return EOVERFLOW;
		at+=(size_t)length;
		for(const char*c=name;*c;c++){
			if(at+1U>=size)return EOVERFLOW;
			out[at++]=(char)(*c>='a'&&*c<='z'?*c-'a'+'A':*c);
		}
		length=snprintf(out+at,size-at,"=%s\n",value);
		if(length<0||(size_t)length>=size-at)return EOVERFLOW;
		at+=(size_t)length;
	}
	*used=at;
	return 0;
}

/* The whole file into a fresh buffer; sysfs reads it at any offset. */
static int power_supply_sysfs_render(const struct power_supply_sysfs_file*file,char**out,size_t*length){
	size_t size=file->property==POWER_SUPPLY_SYSFS_UEVENT?POWER_SUPPLY_SYSFS_UEVENT_MAX:POWER_SUPPLY_SYSFS_VALUE_MAX;
	char*buffer=malloc(size);
	int r=0;
	if(!buffer)return ENOMEM;
	if(file->property==POWER_SUPPLY_SYSFS_UEVENT)r=power_supply_sysfs_uevent(file->psy,buffer,size,length);
	else{
		if(file->property==POWER_SUPPLY_SYSFS_TYPE)snprintf(buffer,size,"%s",power_supply_text(
			power_supply_type_text,ARRAY_SIZE(power_supply_type_text),(int)file->psy->desc->type
		));
		else r=power_supply_sysfs_value(file->psy,(enum power_supply_property)file->property,buffer,size-1U);
		if(!r){
			*length=strlen(buffer);
			buffer[(*length)++]='\n';
		}
	}
	if(r){
		free(buffer);
		return r;
	}
	*out=buffer;
	return 0;
}

static int power_supply_sysfs_size(void*context,size_t*size){
	char*buffer;
	int r=power_supply_sysfs_render(context,&buffer,size);
	if(!r)free(buffer);
	return r;
}

static int power_supply_sysfs_read(void*context,uint64_t offset,void*out,size_t size,size_t*done){
	char*buffer;
	size_t length;
	int r=power_supply_sysfs_render(context,&buffer,&length);
	if(r)return r;
	*done=offset<length?MIN(size,length-(size_t)offset):0;
	if(*done)memcpy(out,buffer+(size_t)offset,*done);
	free(buffer);
	return 0;
}

/* A decimal value, as Linux takes for the numeric properties; one trailing newline is allowed. */
static int power_supply_sysfs_write(void*context,const void*buffer,size_t size){
	const struct power_supply_sysfs_file*file=context;
	union power_supply_propval value={0};
	char text[POWER_SUPPLY_SYSFS_VALUE_MAX],*end;
	long number;
	if(!file||file->property<0)return EACCES;
	if(!size||size>=sizeof(text))return EINVAL;
	memcpy(text,buffer,size);
	text[size]=0;
	if(text[size-1U]=='\n')text[size-1U]=0;
	errno=0;
	number=strtol(text,&end,10);
	if(errno||end==text||*end||number<INT_MIN||number>INT_MAX)return EINVAL;
	value.intval=(int)number;
	return power_supply_set_property(file->psy,(enum power_supply_property)file->property,&value);
}

static struct power_supply_sysfs_file*power_supply_sysfs_file_create(
	power_supply*psy,int property,const char*name
){
	size_t length=sizeof(POWER_SUPPLY_SYSFS_ROOT)+strlen(psy->desc->name)+1U+strlen(name);
	struct power_supply_sysfs_file*file=zalloc(sizeof(*file)+length);
	bool writeable;
	if(!file)return NULL;
	snprintf(file->path,length,POWER_SUPPLY_SYSFS_ROOT"%s/%s",psy->desc->name,name);
	file->psy=psy;
	file->property=property;
	writeable=property>=0&&power_supply_property_is_writeable(psy,(enum power_supply_property)property)==1;
	file->attribute=(sysfs_attribute){
		.path=file->path,
		.mode=writeable?0644:0444,
		.context=file,
		.read=power_supply_sysfs_read,
		.get_size=power_supply_sysfs_size,
		.write=writeable?power_supply_sysfs_write:NULL,
	};
	return file;
}

/* Withdraws the first count files, putting back any it took on failure. */
static int power_supply_sysfs_withdraw(struct power_supply_sysfs_file**files,size_t count){
	for(size_t index=0;index<count;index++){
		int r=sysfs_unregister_attribute(&files[index]->attribute);
		if(!r)continue;
		for(size_t restore=0;restore<index;restore++)
			(void)sysfs_register_attribute(&files[restore]->attribute);
		return r;
	}
	return 0;
}

int power_supply_sysfs_add(power_supply*psy){
	const power_supply_desc*desc=psy->desc;
	size_t capacity=desc->num_properties+2U,count=0;
	struct power_supply_sysfs_file**files;
	int r=0;
	/* A path component cannot hold a slash; such a supply stays unpublished. */
	if(strchr(desc->name,'/'))return EINVAL;
	if(!(files=calloc(capacity,sizeof(*files))))return ENOMEM;
	files[count++]=power_supply_sysfs_file_create(psy,POWER_SUPPLY_SYSFS_TYPE,"type");
	files[count++]=power_supply_sysfs_file_create(psy,POWER_SUPPLY_SYSFS_UEVENT,"uevent");
	for(size_t index=0;index<desc->num_properties;index++){
		enum power_supply_property property=desc->properties[index];
		if((size_t)property>=ARRAY_SIZE(power_supply_property_names)||!power_supply_property_names[property])continue;
		files[count++]=power_supply_sysfs_file_create(psy,(int)property,power_supply_property_names[property]);
	}
	for(size_t index=0;index<count;index++){
		if(!files[index]){
			r=ENOMEM;
			break;
		}
		if((r=sysfs_register_attribute(&files[index]->attribute))!=0){
			(void)power_supply_sysfs_withdraw(files,index);
			break;
		}
	}
	if(r){
		for(size_t index=0;index<count;index++)free(files[index]);
		free(files);
		return r;
	}
	psy->sysfs_files=files;
	psy->sysfs_count=count;
	return 0;
}

int power_supply_sysfs_remove(power_supply*psy){
	int r;
	if(!psy->sysfs_files)return 0;
	if((r=power_supply_sysfs_withdraw(psy->sysfs_files,psy->sysfs_count))!=0)return r;
	for(size_t index=0;index<psy->sysfs_count;index++)free(psy->sysfs_files[index]);
	free(psy->sysfs_files);
	psy->sysfs_files=NULL;
	psy->sysfs_count=0;
	return 0;
}
