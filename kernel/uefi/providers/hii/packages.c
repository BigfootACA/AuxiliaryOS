/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"database-private.h"
#include"string-private.h"
#include"image-private.h"
#include"font-private.h"

/* Opaque tokens are never dereferenced and never reused, including across domains. */
static uintn_t next_handle=1;

uintn_t efi_hii_handle_new(void){
	return __atomic_fetch_add(&next_handle,1,__ATOMIC_RELAXED);
}

efi_hii_list*efi_hii_list_find(efi_hii_database*state,uintn_t handle){
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(record->live&&record->handle==handle)return record;
	}
	return NULL;
}

size_t efi_hii_package_size(const uint8_t*package){
	uint32_t word;
	memcpy(&word,package,sizeof(word));
	return word&EFI_HII_PACKAGE_LENGTH_MASK;
}

uint8_t efi_hii_package_type(const uint8_t*package){
	uint32_t word;
	memcpy(&word,package,sizeof(word));
	return word>>EFI_HII_PACKAGE_TYPE_SHIFT;
}

bool efi_hii_filter_valid(uint64_t type,uintn_t guid,bool wildcard){
	if(type>UINT8_MAX||type==EFI_HII_PACKAGE_END)return false;
	if(type!=EFI_HII_PACKAGE_TYPE_GUID)return !guid;
	return wildcard||guid;
}

bool efi_hii_package_matches(const uint8_t*package,uint8_t type,const efi_guid*guid){
	if(type==EFI_HII_PACKAGE_TYPE_ALL)return true;
	if(type!=efi_hii_package_type(package))return false;
	return type!=EFI_HII_PACKAGE_TYPE_GUID||!guid||!memcmp(package+sizeof(uint32_t),guid,sizeof(*guid));
}

efi_status efi_hii_packages_read(efi_hii_database*state,uintn_t address,uint8_t**out,size_t*size){
	efi_hii_package_list_header header;
	mm_struct*mm=state->domain->mm;
	if(mm_copy_from_user(mm,&header,address,sizeof(header)))return EFI_INVALID_PARAMETER;
	if(header.length>EFI_HII_DATABASE_LIST_LIMIT)return EFI_OUT_OF_RESOURCES;
	if(header.length<sizeof(header)+sizeof(uint32_t)||!efi_provider_user_range(mm,address,header.length,VM_READ))return EFI_INVALID_PARAMETER;
	uint8_t*bytes=malloc(header.length);
	if(!bytes)return EFI_OUT_OF_RESOURCES;
	efi_status status=EFI_INVALID_PARAMETER;
	size_t length=0;
	if(mm_copy_from_user(mm,bytes,address,header.length)||!efi_hii_package_list_valid(bytes,header.length,&length)||length!=header.length)goto fail;
	for(size_t at=sizeof(header);at<length-sizeof(uint32_t);at+=efi_hii_package_size(bytes+at)){
		if(efi_hii_package_type(bytes+at)==EFI_HII_PACKAGE_KEYBOARD_LAYOUT&&
			!efi_hii_keyboard_valid(bytes+at,efi_hii_package_size(bytes+at)))goto fail;
	}
	efi_hii_strings strings={0};
	status=efi_hii_strings_parse(bytes,length,&strings);
	efi_hii_strings_free(&strings);
	if(status!=EFI_SUCCESS)goto fail;
	efi_hii_image_package images={0};
	status=efi_hii_images_parse(bytes,length,&images);
	efi_hii_image_package_free(&images);
	if(status!=EFI_SUCCESS)goto fail;
	efi_hii_fonts fonts={0};
	status=efi_hii_fonts_parse(bytes,length,&fonts);
	efi_hii_fonts_free(&fonts);
	if(status!=EFI_SUCCESS)goto fail;
	*out=bytes;
	*size=length;
	return EFI_SUCCESS;
fail:
	free(bytes);
	return status;
}

static bool selected(const uint8_t*package,const uint8_t*input,size_t size){
	for(size_t at=sizeof(efi_hii_package_list_header);at<size-sizeof(uint32_t);at+=efi_hii_package_size(input+at)){
		const uint8_t*other=input+at;
		const efi_guid*guid=efi_hii_package_type(other)==EFI_HII_PACKAGE_TYPE_GUID?(const void*)(other+sizeof(uint32_t)):NULL;
		if(efi_hii_package_matches(package,efi_hii_package_type(other),guid))return true;
	}
	return false;
}

efi_status efi_hii_packages_update(efi_hii_list*record,const uint8_t*input,size_t size,uint8_t**out,size_t*length){
	size_t total=size;
	for(size_t at=sizeof(efi_hii_package_list_header);at<record->size-sizeof(uint32_t);at+=efi_hii_package_size(record->bytes+at)){
		if(!selected(record->bytes+at,input,size))total+=efi_hii_package_size(record->bytes+at);
	}
	if(total>EFI_HII_DATABASE_LIST_LIMIT)return EFI_OUT_OF_RESOURCES;
	uint8_t*bytes=malloc(total);
	if(!bytes)return EFI_OUT_OF_RESOURCES;
	memcpy(bytes,record->bytes,sizeof(efi_hii_package_list_header));
	efi_hii_package_list_header header;
	memcpy(&header,bytes,sizeof(header));
	header.length=total;
	memcpy(bytes,&header,sizeof(header));
	size_t offset=sizeof(header);
	for(size_t at=sizeof(header);at<record->size-sizeof(uint32_t);at+=efi_hii_package_size(record->bytes+at)){
		size_t package_size=efi_hii_package_size(record->bytes+at);
		if(!selected(record->bytes+at,input,size)){
			memcpy(bytes+offset,record->bytes+at,package_size);
			offset+=package_size;
		}
	}
	memcpy(bytes+offset,input+sizeof(header),size-sizeof(header));
	*out=bytes;
	*length=total;
	return EFI_SUCCESS;
}

efi_status efi_hii_packages_path(efi_hii_database*state,uintn_t driver,uint8_t**bytes,size_t*size){
	if(!driver)return EFI_SUCCESS;
	uintn_t interface=0;
	efi_status status=efi_protocol_lookup(state->domain,driver,&gEfiDevicePathProtocolGuid,&interface);
	if(status==EFI_NOT_FOUND||status==EFI_UNSUPPORTED)return EFI_SUCCESS;
	if(status!=EFI_SUCCESS)return status;
	void*path=NULL;
	size_t length=0;
	status=efi_protocol_read_path(state->domain,interface,&path,&length);
	if(status!=EFI_SUCCESS)return status;
	size_t package_size=sizeof(uint32_t)+length,total=*size+package_size;
	if(total>EFI_HII_DATABASE_LIST_LIMIT){
		free(path);
		return EFI_OUT_OF_RESOURCES;
	}
	uint8_t*expanded=realloc(*bytes,total);
	if(!expanded){
		free(path);
		return EFI_OUT_OF_RESOURCES;
	}
	uint32_t word=((uint32_t)EFI_HII_PACKAGE_DEVICE_PATH<<EFI_HII_PACKAGE_TYPE_SHIFT)|(uint32_t)package_size;
	memcpy(expanded+*size-sizeof(word),&word,sizeof(word));
	memcpy(expanded+*size,path,length);
	word=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|(uint32_t)sizeof(word);
	memcpy(expanded+total-sizeof(word),&word,sizeof(word));
	efi_hii_package_list_header header;
	memcpy(&header,expanded,sizeof(header));
	header.length=total;
	memcpy(expanded,&header,sizeof(header));
	free(path);
	*bytes=expanded;
	*size=total;
	return EFI_SUCCESS;
}

efi_status efi_hii_event_package_append(
	efi_hii_operation*operation,efi_hii_list*record,const uint8_t*bytes,size_t size,efi_hii_database_notify_type action
){
	efi_hii_package_event*event=zalloc(sizeof(*event));
	if(!event)return EFI_OUT_OF_RESOURCES;
	event->size=size;
	if(!(event->bytes=malloc(size))){
		free(event);
		return EFI_OUT_OF_RESOURCES;
	}
	memcpy(event->bytes,bytes,size);
	event->record=record;
	event->action=action;
	*operation->tail=event;
	operation->tail=&event->next;
	return EFI_SUCCESS;
}

efi_status efi_hii_events_append(
	efi_hii_operation*operation,efi_hii_list*record,const uint8_t*bytes,size_t size,
	const uint8_t*filter,size_t filter_size,efi_hii_database_notify_type action
){
	for(size_t at=sizeof(efi_hii_package_list_header);at<size-sizeof(uint32_t);at+=efi_hii_package_size(bytes+at)){
		if(filter&&!selected(bytes+at,filter,filter_size))continue;
		efi_status status=efi_hii_event_package_append(operation,record,bytes+at,efi_hii_package_size(bytes+at),action);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}
