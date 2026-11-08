/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"database-private.h"

bool efi_hii_keyboard_valid(const uint8_t*package,size_t size){
	efi_hii_keyboard_package_hdr header;
	if(size<sizeof(header))return false;
	memcpy(&header,package,sizeof(header));
	size_t at=sizeof(header);
	for(unsigned i=0;i<header.count;i++){
		efi_hii_keyboard_layout layout;
		if(sizeof(layout)>size-at)return false;
		memcpy(&layout,package+at,sizeof(layout));
		size_t descriptors=sizeof(layout)+(size_t)layout.count*sizeof(efi_key_descriptor);
		if(layout.length>size-at||layout.length<descriptors||layout.offset<descriptors||
			layout.offset>layout.length||sizeof(uint16_t)>layout.length-layout.offset)return false;
		uint16_t count;
		memcpy(&count,package+at+layout.offset,sizeof(count));
		size_t cursor=layout.offset+sizeof(count);
		for(unsigned description=0;description<count;description++){
			bool space=false,terminated=false;
			while(sizeof(char16)<=layout.length-cursor){
				char16 character;
				memcpy(&character,package+at+cursor,sizeof(character));
				cursor+=sizeof(character);
				if(character==' ')space=true;
				if(!character){
					terminated=true;
					break;
				}
			}
			if(!space||!terminated)return false;
		}
		at+=layout.length;
	}
	return at==size;
}

static const uint8_t*find_layout(efi_hii_database*state,const efi_guid*guid,size_t*size){
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		for(size_t at=sizeof(efi_hii_package_list_header);at<record->size-sizeof(uint32_t);at+=efi_hii_package_size(record->bytes+at)){
			const uint8_t*package=record->bytes+at;
			if(efi_hii_package_type(package)!=EFI_HII_PACKAGE_KEYBOARD_LAYOUT)continue;
			efi_hii_keyboard_package_hdr header;
			memcpy(&header,package,sizeof(header));
			size_t offset=sizeof(header);
			for(unsigned i=0;i<header.count;i++){
				efi_hii_keyboard_layout layout;
				memcpy(&layout,package+offset,sizeof(layout));
				if(!memcmp(&layout.guid,guid,sizeof(*guid))){
					*size=layout.length;
					return package+offset;
				}
				offset+=layout.length;
			}
		}
	}
	return NULL;
}

static efi_status find_layouts(efi_hii_database*state,const uint64_t*args){
	uint16_t capacity;
	if(!efi_hii_output(state,args[1],sizeof(capacity))||mm_copy_from_user(state->domain->mm,&capacity,args[1],sizeof(capacity))||
		(capacity&&!args[2]))return EFI_INVALID_PARAMETER;
	size_t count=0;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		for(size_t at=sizeof(efi_hii_package_list_header);at<record->size-sizeof(uint32_t);at+=efi_hii_package_size(record->bytes+at)){
			if(efi_hii_package_type(record->bytes+at)!=EFI_HII_PACKAGE_KEYBOARD_LAYOUT)continue;
			efi_hii_keyboard_package_hdr header;
			memcpy(&header,record->bytes+at,sizeof(header));
			count+=header.count;
		}
	}
	if(!count)return EFI_NOT_FOUND;
	if(count>UINT16_MAX/sizeof(efi_guid))return EFI_OUT_OF_RESOURCES;
	uint16_t bytes=count*sizeof(efi_guid);
	if(capacity<bytes){
		if(mm_copy_to_user(state->domain->mm,args[1],&bytes,sizeof(bytes)))return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(!efi_hii_output(state,args[2],bytes))return EFI_INVALID_PARAMETER;
	efi_guid*guids=malloc(bytes);
	if(!guids)return EFI_OUT_OF_RESOURCES;
	size_t index=0;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		for(size_t at=sizeof(efi_hii_package_list_header);at<record->size-sizeof(uint32_t);at+=efi_hii_package_size(record->bytes+at)){
			const uint8_t*package=record->bytes+at;
			if(efi_hii_package_type(package)!=EFI_HII_PACKAGE_KEYBOARD_LAYOUT)continue;
			efi_hii_keyboard_package_hdr header;
			memcpy(&header,package,sizeof(header));
			size_t offset=sizeof(header);
			for(unsigned i=0;i<header.count;i++){
				efi_hii_keyboard_layout layout;
				memcpy(&layout,package+offset,sizeof(layout));
				memcpy(&guids[index++],layout.guid,sizeof(efi_guid));
				offset+=layout.length;
			}
		}
	}
	int error=mm_copy_to_user(state->domain->mm,args[2],guids,bytes)||mm_copy_to_user(state->domain->mm,args[1],&bytes,sizeof(bytes));
	free(guids);
	return error?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

efi_status efi_hii_keyboard_method(efi_hii_database*state,unsigned method,const uint64_t*args){
	if(method==EFI_HII_FIND_LAYOUTS)return find_layouts(state,args);
	efi_guid guid;
	if((method==EFI_HII_SET_LAYOUT&&!args[1])||
		(args[1]&&mm_copy_from_user(state->domain->mm,&guid,args[1],sizeof(guid))))return EFI_INVALID_PARAMETER;
	size_t size=state->current_size;
	const uint8_t*layout=state->current_layout;
	if(args[1])layout=find_layout(state,&guid,&size);
	if(method==EFI_HII_SET_LAYOUT){
		if(!layout)return EFI_NOT_FOUND;
		uint8_t*copy=malloc(size);
		if(!copy)return EFI_OUT_OF_RESOURCES;
		memcpy(copy,layout,size);
		free(state->current_layout);
		state->current_layout=copy;
		state->current_size=size;
		static const efi_guid changed=EFI_HII_SET_KEYBOARD_LAYOUT_EVENT_GUID;
		efi_events_signal_group(state->domain,&changed);
		return EFI_SUCCESS;
	}
	uint16_t capacity;
	if(!efi_hii_output(state,args[2],sizeof(capacity))||mm_copy_from_user(state->domain->mm,&capacity,args[2],sizeof(capacity))||
		(capacity&&!args[3]))return EFI_INVALID_PARAMETER;
	if(!layout)return EFI_NOT_FOUND;
	uint16_t bytes=size;
	if(capacity<bytes){
		if(mm_copy_to_user(state->domain->mm,args[2],&bytes,sizeof(bytes)))return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(!efi_hii_output(state,args[3],bytes)||mm_copy_to_user(state->domain->mm,args[3],layout,bytes)||
		mm_copy_to_user(state->domain->mm,args[2],&bytes,sizeof(bytes)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}
