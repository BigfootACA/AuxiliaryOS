/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-state.h"

static size_t name_bytes(const char16*name,size_t characters){
	if(!name)return 0;
	if(characters>EFI_RETAINED_NAME_CHARACTERS)characters=EFI_RETAINED_NAME_CHARACTERS;
	for(size_t i=0;i<characters;i++)if(!name[i])return (i+1)*sizeof(char16);
	return 0;
}

static const efi_retained_variable*record_at(efi_retained_state*state,size_t offset){
	if(state->variable_bytes>sizeof(state->variables)||offset>state->variable_bytes)return NULL;
	size_t remaining=state->variable_bytes-offset;
	if(remaining<sizeof(efi_retained_variable))return NULL;
	const efi_retained_variable*record=(const void*)(state->variables+offset);
	if(
		record->record_bytes<sizeof(*record)||record->record_bytes>remaining||record->record_bytes%sizeof(uint64_t)||
		record->name_bytes<2*sizeof(char16)||record->name_bytes%sizeof(char16)||
		record->name_bytes>EFI_RETAINED_NAME_CHARACTERS*sizeof(char16)||record->data_bytes>EFI_RETAINED_VARIABLE_MAX||
		record->name_bytes+record->data_bytes>record->record_bytes-sizeof(*record)||
		!(record->attributes&EFI_VARIABLE_RUNTIME_ACCESS)
	)return NULL;
	const char16*name=(const void*)(record+1);
	if(name_bytes(name,record->name_bytes/sizeof(char16))!=record->name_bytes)return NULL;
	return record;
}

efi_status efi_retained_variable_get(
	efi_retained_state*state,const char16*name,const efi_guid*guid,uint32_t*attributes,uintn_t*size,void*data
){
	size_t bytes=name_bytes(name,EFI_RETAINED_NAME_CHARACTERS);
	if(!guid||!size||bytes<=sizeof(char16))return EFI_INVALID_PARAMETER;
	for(size_t offset=0;offset<state->variable_bytes;){
		const efi_retained_variable*record=record_at(state,offset);
		if(!record)return EFI_DEVICE_ERROR;
		if(record->name_bytes==bytes&&!memcmp(&record->guid,guid,sizeof(*guid))&&!memcmp(record+1,name,bytes)){
			if(attributes)*attributes=record->attributes;
			if(*size<record->data_bytes){
				*size=record->data_bytes;
				return EFI_BUFFER_TOO_SMALL;
			}
			if(!data)return EFI_INVALID_PARAMETER;
			memcpy(data,(const uint8_t*)(record+1)+bytes,record->data_bytes);
			*size=record->data_bytes;
			return EFI_SUCCESS;
		}
		offset+=record->record_bytes;
	}
	return EFI_NOT_FOUND;
}

efi_status efi_retained_variable_next(efi_retained_state*state,uintn_t*size,char16*name,efi_guid*guid){
	if(!size||!name||!guid||*size<sizeof(char16))return EFI_INVALID_PARAMETER;
	size_t bytes=name_bytes(name,*size/sizeof(char16));
	if(!bytes)return EFI_INVALID_PARAMETER;
	bool choose=!name[0],matched=choose;
	for(size_t offset=0;offset<state->variable_bytes;){
		const efi_retained_variable*record=record_at(state,offset);
		if(!record)return EFI_DEVICE_ERROR;
		if(choose){
			if(*size<record->name_bytes){
				*size=record->name_bytes;
				return EFI_BUFFER_TOO_SMALL;
			}
			memcpy(name,record+1,record->name_bytes);
			*size=record->name_bytes;
			*guid=record->guid;
			return EFI_SUCCESS;
		}
		if(record->name_bytes==bytes&&!memcmp(&record->guid,guid,sizeof(*guid))&&!memcmp(record+1,name,bytes))
			choose=matched=true;
		offset+=record->record_bytes;
	}
	return matched?EFI_NOT_FOUND:EFI_INVALID_PARAMETER;
}

efi_status efi_retained_variable_query(efi_retained_state*state,uint32_t attributes,uint64_t*max,uint64_t*remaining,uint64_t*size){
	if(!max||!remaining||!size)return EFI_INVALID_PARAMETER;
	if(attributes&~EFI_VARIABLE_ATTRIBUTES_MASK)return EFI_INVALID_PARAMETER;
	uint32_t required=EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;
	if((attributes&required)!=required)return EFI_INVALID_PARAMETER;
	if(attributes&~(required|EFI_VARIABLE_APPEND_WRITE))return EFI_UNSUPPORTED;
	*max=EFI_RETAINED_VARIABLE_BYTES;
	*remaining=state->variable_storage_used<*max?*max-state->variable_storage_used:0;
	*size=EFI_RETAINED_VARIABLE_MAX;
	return EFI_SUCCESS;
}
