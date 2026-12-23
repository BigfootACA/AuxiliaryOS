/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"store.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

/* The display order, or every OS loader of a store that has none. */
bcd_object**boot_order(bcd_store*store,size_t*count){
	bcd_object**order,**objects;
	*count=0;
	order=bcd_store_display_order(store);
	if(order){
		while(order[*count])(*count)++;
		return order;
	}
	if(!(objects=bcd_store_objects(store)))return NULL;
	size_t found=0;
	for(size_t i=0;objects[i];i++)if(bcd_object_type(objects[i])==0x10200003)found++;
	if(!(order=calloc(found+1,sizeof(*order)))){free(objects);return NULL;}
	for(size_t i=0;objects[i];i++)
		if(bcd_object_type(objects[i])==0x10200003)
			order[(*count)++]=objects[i];
	free(objects);
	return order;
}

size_t boot_order_occurrence(bcd_object*const*order,size_t index){
	size_t occurrence=0;
	for(size_t i=0;i<index;i++)if(order[i]==order[index])occurrence++;
	return occurrence;
}

size_t boot_order_find(
	bcd_object*const*order,size_t count,const bcd_object*object,size_t occurrence
){
	for(size_t i=0;i<count;i++)
		if(order[i]==object&&!occurrence--)return i;
	return count;
}

bool boot_order_move(
	bcd_object**order,size_t count,const bcd_object*object,size_t occurrence,int delta
){
	size_t index=boot_order_find(order,count,object,occurrence);
	bcd_object*swap;
	if(index>=count||(delta!=-1&&delta!=1))return false;
	if(delta<0?!index:index+1>=count)return false;
	swap=order[index+delta];
	order[index+delta]=order[index],order[index]=swap;
	return true;
}

/* A boot entry may be deleted or made the default; a boot manager may not. */
bool boot_object_is_entry(bcd_object*object){
	uint32_t type=bcd_object_type(object),image=(type>>20)&0xf;
	return object&&(type>>28)==1&&image>=2&&image<=4;
}

void boot_device_fields_clear(boot_device_fields*fields){
	free(fields->container),free(fields->path),free(fields->options);
	memset(fields,0,sizeof(*fields));
}

void boot_device_fields_load(bcd_device*device,boot_device_fields*fields){
	char*text=device?bcd_device_text(device):NULL;
	uint32_t type=0;
	memset(fields,0,sizeof(*fields));
	if(device){
		bcd_device_kind kind=bcd_device_get_kind(device);
		if(kind==BCD_DEVICE_KIND_MBR_PARTITION||
			kind==BCD_DEVICE_KIND_MBR_DISK){
			snprintf(fields->signature,sizeof(fields->signature),"%08x",
				device->disk_signature);
			snprintf(fields->offset,sizeof(fields->offset),"%016llx",
				(unsigned long long)device->partition_offset);
			type=kind==BCD_DEVICE_KIND_MBR_DISK?BOOT_DATA_MBR_DISK:
				BOOT_DATA_MBR_PARTITION;
		}else if(kind==BCD_DEVICE_KIND_GPT_PARTITION||
			kind==BCD_DEVICE_KIND_GPT_DISK){
			bcd_guid_format(&device->disk,fields->disk,sizeof(fields->disk));
			bcd_guid_format(&device->partition,fields->partition,
				sizeof(fields->partition));
			type=kind==BCD_DEVICE_KIND_GPT_DISK?BOOT_DATA_GPT_DISK:
				BOOT_DATA_GPT_PARTITION;
		}else if(kind==BCD_DEVICE_KIND_LOCATE)type=BOOT_DATA_LOCATE;
		else if(kind==BCD_DEVICE_KIND_WIM)type=BOOT_DATA_WIM;
		else if(kind==BCD_DEVICE_KIND_VHD)type=BOOT_DATA_VHD;
	}
	if((type==BOOT_DATA_WIM||type==BOOT_DATA_VHD)&&text){
		size_t prefix=type==BOOT_DATA_WIM?9:5;
		const char*closing=strchr(text+prefix,']');
		const char*comma=type==BOOT_DATA_WIM&&closing?
			strrchr(closing+1,','):NULL;
		const char*end=type==BOOT_DATA_WIM?comma:text+strlen(text);
		if(closing&&end){
			fields->container=strndup(text+prefix,(size_t)(closing-text-prefix));
			fields->path=strndup(closing+1,(size_t)(end-closing-1));
			fields->options=comma?strndup(comma+1,strlen(comma+1)):strdup("");
		}
	}
	/* The defaults of a part the stored device does not have. */
	if(!fields->container)fields->container=strdup("boot");
	if(!fields->path)fields->path=strdup("");
	if(!fields->options)fields->options=strdup("");
	fields->form=type;
	free(text);
}

char*boot_device_compose(const boot_device_fields*fields){
	char*text=NULL;
	int result=0;
	switch(fields->form){
	case BOOT_DATA_BOOT:return strdup("boot");
	case BOOT_DATA_GPT_PARTITION:
		result=asprintf(&text,"partition=%s:%s",fields->disk,fields->partition);
	break;
	case BOOT_DATA_MBR_PARTITION:
		result=asprintf(&text,"partition=mbr:%s:%s",
			fields->signature,fields->offset);
	break;
	case BOOT_DATA_WIM:
		result=asprintf(&text,"ramdisk=[%s]%s,%s",
			fields->container,fields->path,fields->options);
	break;
	case BOOT_DATA_LOCATE:return strdup("locate=virtualdisk");
	case BOOT_DATA_VHD:
		result=asprintf(&text,"vhd=[%s]%s",fields->container,fields->path);
	break;
	case BOOT_DATA_GPT_DISK:
		result=asprintf(&text,"disk=%s",fields->disk);
	break;
	case BOOT_DATA_MBR_DISK:
		result=asprintf(&text,"disk=mbr:%s",fields->signature);
	break;
	default:return errno=EINVAL,NULL;
	}
	return result<0?NULL:text;
}

int boot_device_save(bcd_object*object,uint32_t type,const char*text){
	bcd_element*element;
	bcd_device parsed;
	if(!object||!text)return -(errno=EINVAL);
	if(bcd_device_parse_text(text,&parsed)<0)return -1;
	bcd_device_clear(&parsed);
	element=bcd_object_element_by_type(object,type);
	if(!element&&!(element=bcd_object_create_element(object,type)))return -1;
	return bcd_element_set_device_text(element,text);
}

static int boot_set_number(bcd_object*object,uint32_t type,const char*text){
	bcd_element*element;
	unsigned long long value;
	char*end;
	if(!*text)return -(errno=EINVAL);
	errno=0,value=strtoull(text,&end,0);
	if(errno||end==text||*end)return -(errno=EINVAL);
	if(!(element=bcd_object_element_by_type(object,type))&&
		!(element=bcd_object_create_element(object,type)))return -1;
	return bcd_element_set_number(element,value);
}

int boot_app_item_apply(bcd_object*object,const boot_app_item*item){
	uint32_t type=bcd_object_type(object);
	if(!object||!item||!type)return -(errno=EINVAL);
	if(item->locale&&*item->locale&&
		bcd_locale_validate(item->locale,strlen(item->locale))<0)return -1;
	if(item->title&&bcd_object_set_description(object,item->title)<0)return -1;
	if(item->locale&&*item->locale){
		if(bcd_object_set_string(object,0x12000005,item->locale)<0)return -1;
	}else if(item->locale){
		bcd_element*element=bcd_object_element_by_type(object,0x12000005);
		if(element&&bcd_object_delete_element(object,element)<0)return -1;
	}
	if(item->inherited&&
		bcd_object_set_guid_list_text(object,0x14000006,item->inherited)<0)return -1;
	if(type==0x10200003||type==0x20200003||type==0x1020000a){
		if(item->path&&item->path[0]&&
			bcd_object_set_string(object,0x12000002,item->path)<0)return -1;
		if(item->root&&item->root[0]&&
			bcd_object_set_string(object,0x22000002,item->root)<0)return -1;
	}
	if(type==0x10200005||type==0x20200005){
		if(item->pass&&item->pass[0]&&
			boot_set_number(object,0x25000001,item->pass)<0)return -(errno=EINVAL);
		if(item->failure&&item->failure[0]&&
			boot_set_number(object,0x25000003,item->failure)<0)return -(errno=EINVAL);
	}
	if(type==0x10200004||type==0x20200004){
		if(item->resume_custom>=0&&
			bcd_object_set_boolean(object,0x26000003,item->resume_custom)<0)return -1;
		if(item->resume_debug>=0&&
			bcd_object_set_boolean(object,0x26000006,item->resume_debug)<0)return -1;
	}
	return 0;
}
