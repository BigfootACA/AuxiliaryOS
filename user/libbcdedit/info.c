/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bcd-internal.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define INFO_DESCRIPTION 0x12000004U
#define INFO_LOCALE 0x12000005U
#define INFO_DEFAULT 0x23000003U
#define INFO_RESUME 0x23000006U
#define INFO_DISPLAY_ORDER 0x24000001U
#define INFO_BOOT_SEQUENCE 0x24000002U
#define INFO_TOOLS_ORDER 0x24000010U
#define INFO_TIMEOUT 0x25000004U
#define INFO_ATTEMPT_RESUME 0x26000005U
#define INFO_DISPLAY_MENU 0x26000020U
#define INFO_NO_ERROR_DISPLAY 0x26000021U
#define INFO_PROCESS_ACTIONS 0x26000028U
#define INFO_PERSIST_SEQUENCE 0x26000031U
#define INFO_ADVANCED_OPTIONS 0x16000040U
#define INFO_OPTIONS_EDIT 0x16000041U
#define INFO_INTEGRITY_CHECKS 0x16000048U

static bool info_guid_zero(const bcd_guid*guid){
	static const bcd_guid zero;
	return !memcmp(guid,&zero,sizeof(*guid));
}

static int info_list_read(
	bcd_object*manager,uint32_t type,bcd_guid**guids,size_t*count
){
	bcd_element*element=bcd_object_element_by_type(manager,type);
	char**strings;
	size_t used;
	if(!element)return 0;
	if(element->format!=BCD_FORMAT_OBJECT_LIST||
		!(strings=bcd_element_strings(element)))
		return -(errno=EINVAL);
	for(used=0;strings[used];used++);
	if(used){
		if(!(*guids=calloc(used,sizeof(**guids)))){free(strings);return -1;}
		for(size_t index=0;index<used;index++)
			if(!bcd_guid_parse(strings[index],&(*guids)[index]))
				goto invalid;
	}
	for(size_t index=0;index<used;index++)free(strings[index]);
	free(strings);
	*count=used;
	return 0;
	invalid:
	for(size_t index=0;index<used;index++)free(strings[index]);
	free(strings),free(*guids);
	*guids=NULL,errno=EINVAL;
	return -1;
}

static int info_object_read(
	bcd_object*manager,uint32_t type,bool*present,bcd_guid*guid
){
	bcd_element*element=bcd_object_element_by_type(manager,type);
	if(!element)return 0;
	if(element->format!=BCD_FORMAT_OBJECT||!bcd_element_guid(element,guid))
		return -(errno=EINVAL);
	*present=true;
	return 0;
}

int bcd_store_read_boot_info(bcd_store*store,bcd_boot_info*info){
	bcd_object*manager;
	bcd_element*element;
	if(!store||!info)return -(errno=EINVAL);
	memset(info,0,sizeof(*info));
	if(!(manager=bcd_store_boot_manager(store)))return -1;
	info->description=bcd_object_description(manager);
	if((element=bcd_object_element_by_type(manager,INFO_LOCALE))){
		if(!(info->locale=bcd_element_string(element)))goto fail;
	}
	if((element=bcd_object_element_by_type(manager,INFO_TIMEOUT))){
		if(!element->value_length||element->value_length>8||
			element->format!=BCD_FORMAT_INTEGER)
			goto invalid;
		info->has_timeout=true;
		info->timeout=(uint32_t)bcd_element_number(element,0);
	}
	info->display_boot_menu=bcd_object_boolean(manager,INFO_DISPLAY_MENU,false);
	info->no_error_display=bcd_object_boolean(manager,INFO_NO_ERROR_DISPLAY,false);
	info->attempt_resume=bcd_object_boolean(manager,INFO_ATTEMPT_RESUME,false);
	info->process_custom_actions_first=
		bcd_object_boolean(manager,INFO_PROCESS_ACTIONS,false);
	info->persist_boot_sequence=
		bcd_object_boolean(manager,INFO_PERSIST_SEQUENCE,false);
	info->disable_integrity_checks=
		bcd_object_boolean(manager,INFO_INTEGRITY_CHECKS,false);
	info->display_advanced_options=
		bcd_object_boolean(manager,INFO_ADVANCED_OPTIONS,false);
	info->display_options_edit=
		bcd_object_boolean(manager,INFO_OPTIONS_EDIT,false);
	if(info_object_read(manager,INFO_DEFAULT,
		&info->has_default_object,&info->default_object)<0||
		info_object_read(manager,INFO_RESUME,
		&info->has_resume_object,&info->resume_object)<0)
		goto fail;
	if(info_list_read(manager,INFO_DISPLAY_ORDER,
		&info->display_order,&info->display_order_count)<0||
		info_list_read(manager,INFO_BOOT_SEQUENCE,
		&info->boot_sequence,&info->boot_sequence_count)<0||
		info_list_read(manager,INFO_TOOLS_ORDER,
		&info->tools_display_order,&info->tools_display_order_count)<0)
		goto fail;
	info->has_display_order=
		bcd_object_element_by_type(manager,INFO_DISPLAY_ORDER)!=NULL;
	info->has_boot_sequence=
		bcd_object_element_by_type(manager,INFO_BOOT_SEQUENCE)!=NULL;
	info->has_tools_display_order=
		bcd_object_element_by_type(manager,INFO_TOOLS_ORDER)!=NULL;
	return 0;
	invalid:
	errno=EINVAL;
	fail:
	bcd_boot_info_clear(info);
	return -1;
}

void bcd_boot_info_clear(bcd_boot_info*info){
	if(!info)return;
	free(info->description);
	free(info->locale);
	free(info->display_order);
	free(info->boot_sequence);
	free(info->tools_display_order);
	memset(info,0,sizeof(*info));
}

static int info_lookup(
	bcd_store*store,const bcd_guid*guid,bcd_object**object
){
	char text[40];
	if(!store||!guid||!object||info_guid_zero(guid))
		return -(errno=EINVAL);
	bcd_guid_format(guid,text,sizeof(text));
	if(!(*object=bcd_store_object(store,text)))return -1;
	return 0;
}

static int info_reference_validate(
	bcd_store*store,const bcd_guid*guid,uint32_t type
){
	bcd_object*object;
	if(info_lookup(store,guid,&object)<0)return -1;
	if(!bcd_object_is_app_item(object))return -(errno=EINVAL);
	if(type&&bcd_object_type(object)!=type)return -(errno=EINVAL);
	return 0;
}

static int info_list_validate(
	bcd_store*store,const bcd_guid*guids,size_t count
){
	if(count&&!guids)return -(errno=EINVAL);
	for(size_t index=0;index<count;index++){
		bcd_object*object;
		if(info_lookup(store,&guids[index],&object)<0)return -1;
		if(!bcd_object_is_app_item(object))return -(errno=EINVAL);
		for(size_t other=0;other<index;other++)
			if(bcd_guid_equal(&guids[index],&guids[other]))
				return -(errno=EINVAL);
	}
	return 0;
}

int bcd_boot_info_validate(bcd_store*store,const bcd_boot_info*info){
	bcd_object*resume;
	if(!store||!info||!store->write)return -(errno=EACCES);
	if(info->locale&&bcd_locale_validate(
		info->locale,strlen(info->locale))<0)return -1;
	if(info->has_default_object&&info_reference_validate(
		store,&info->default_object,0)<0)return -1;
	if(info->has_resume_object){
		if(info_lookup(store,&info->resume_object,&resume)<0)return -1;
		if(!bcd_object_is_app_item(resume)||
			(bcd_object_type(resume)!=0x10200004&&
			bcd_object_type(resume)!=0x20200004))
			return -(errno=EINVAL);
	}
	if(info->has_display_order&&info_list_validate(store,
		info->display_order,info->display_order_count)<0)return -1;
	if(info->has_boot_sequence&&info_list_validate(store,
		info->boot_sequence,info->boot_sequence_count)<0)return -1;
	if(info->has_tools_display_order&&info_list_validate(store,
		info->tools_display_order,info->tools_display_order_count)<0)return -1;
	errno=0;
	return 0;
}

static int info_set_string(bcd_object*object,uint32_t type,const char*text){
	bcd_element*element;
	if(text&&*text)return bcd_object_set_string(object,type,text);
	element=bcd_object_element_by_type(object,type);
	if(!element)return 0;
	return bcd_object_delete_element(object,element);
}

static int info_set_boolean(bcd_object*object,uint32_t type,bool value){
	if(!value&&!bcd_object_element_by_type(object,type))return 0;
	return bcd_object_set_boolean(object,type,value);
}

static int info_set_reference(
	bcd_object*object,uint32_t type,bool present,const bcd_guid*guid
){
	bcd_element*element;
	char text[40];
	if(!present)goto remove;
	if(!bcd_guid_format(guid,text,sizeof(text)))return -1;
	return bcd_object_set_string(object,type,text);
	remove:
	element=bcd_object_element_by_type(object,type);
	if(!element)return 0;
	return bcd_object_delete_element(object,element);
}

static int info_set_list(
	bcd_object*object,uint32_t type,bool present,
	const bcd_guid*guids,size_t count
){
	if(!present)return 0;
	return bcd_object_set_guid_list(object,type,guids,count);
}

int bcd_store_write_boot_info_fields(
	bcd_store*store,const bcd_boot_info*info,unsigned fields
){
	bcd_object*manager;
	bcd_boot_info checked;
	if(!info)return -(errno=EINVAL);
	/* What stays as stored is not checked: it is not being written. */
	checked=*info;
	if(!(fields&BCD_INFO_LOCALE))checked.locale=NULL;
	if(!(fields&BCD_INFO_DEFAULT))checked.has_default_object=false;
	if(!(fields&BCD_INFO_RESUME))checked.has_resume_object=false;
	if(!(fields&BCD_INFO_DISPLAY_ORDER))checked.has_display_order=false;
	if(!(fields&BCD_INFO_BOOT_SEQUENCE))checked.has_boot_sequence=false;
	if(!(fields&BCD_INFO_TOOLS_ORDER))checked.has_tools_display_order=false;
	if(bcd_boot_info_validate(store,&checked)<0)return -1;
	if(!(manager=bcd_store_boot_manager(store)))return -1;
	if(fields&BCD_INFO_DESCRIPTION&&
		info_set_string(manager,INFO_DESCRIPTION,info->description)<0)return -1;
	if(fields&BCD_INFO_LOCALE&&
		info_set_string(manager,INFO_LOCALE,info->locale)<0)return -1;
	if(fields&BCD_INFO_TIMEOUT&&info->has_timeout){
		bcd_element*element=bcd_object_element_by_type(manager,INFO_TIMEOUT);
		if((!element&&!(element=bcd_object_create_element(
			manager,INFO_TIMEOUT)))||
			bcd_element_set_number(element,info->timeout)<0)return -1;
	}else if(fields&BCD_INFO_TIMEOUT){
		bcd_element*element=bcd_object_element_by_type(manager,INFO_TIMEOUT);
		if(element&&bcd_object_delete_element(manager,element)<0)return -1;
	}
	const struct{
		unsigned field;
		uint32_t type;
		bool value;
	}switches[]={
		{BCD_INFO_DISPLAY_MENU,INFO_DISPLAY_MENU,info->display_boot_menu},
		{BCD_INFO_NO_ERROR_DISPLAY,INFO_NO_ERROR_DISPLAY,info->no_error_display},
		{BCD_INFO_ATTEMPT_RESUME,INFO_ATTEMPT_RESUME,info->attempt_resume},
		{BCD_INFO_PROCESS_ACTIONS,INFO_PROCESS_ACTIONS,
			info->process_custom_actions_first},
		{BCD_INFO_PERSIST_SEQUENCE,INFO_PERSIST_SEQUENCE,info->persist_boot_sequence},
		{BCD_INFO_INTEGRITY_CHECKS,INFO_INTEGRITY_CHECKS,
			info->disable_integrity_checks},
		{BCD_INFO_ADVANCED_OPTIONS,INFO_ADVANCED_OPTIONS,
			info->display_advanced_options},
		{BCD_INFO_OPTIONS_EDIT,INFO_OPTIONS_EDIT,info->display_options_edit},
	};
	for(size_t index=0;index<sizeof(switches)/sizeof(switches[0]);index++)
		if(fields&switches[index].field&&info_set_boolean(
			manager,switches[index].type,switches[index].value)<0)return -1;
	if(fields&BCD_INFO_DEFAULT&&info_set_reference(manager,INFO_DEFAULT,
		info->has_default_object,&info->default_object)<0)return -1;
	if(fields&BCD_INFO_RESUME&&info_set_reference(manager,INFO_RESUME,
		info->has_resume_object,&info->resume_object)<0)return -1;
	if(fields&BCD_INFO_DISPLAY_ORDER&&info_set_list(manager,INFO_DISPLAY_ORDER,
		info->has_display_order,
		info->display_order,info->display_order_count)<0)return -1;
	if(fields&BCD_INFO_BOOT_SEQUENCE&&info_set_list(manager,INFO_BOOT_SEQUENCE,
		info->has_boot_sequence,
		info->boot_sequence,info->boot_sequence_count)<0)return -1;
	if(fields&BCD_INFO_TOOLS_ORDER&&info_set_list(manager,INFO_TOOLS_ORDER,
		info->has_tools_display_order,
		info->tools_display_order,info->tools_display_order_count)<0)return -1;
	return 0;
}

int bcd_store_write_boot_info(bcd_store*store,const bcd_boot_info*info){
	return bcd_store_write_boot_info_fields(store,info,BCD_INFO_ALL);
}
