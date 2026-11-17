/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"config-private.h"
#include"ifr-private.h"
#include<kernel/firmware/efi-variable.h>
#include<kernel/crypt/crypto.h>

const uint8_t*efi_hii_config_record_path(const efi_hii_list*record,size_t*size){
	for(size_t at=sizeof(efi_hii_package_list_header);at<record->size-sizeof(uint32_t);at+=efi_hii_package_size(record->bytes+at)){
		if(efi_hii_package_type(record->bytes+at)!=EFI_HII_PACKAGE_DEVICE_PATH)continue;
		*size=efi_hii_package_size(record->bytes+at)-sizeof(efi_hii_package_header);
		return record->bytes+at+sizeof(efi_hii_package_header);
	}
	return NULL;
}

static efi_status read_variable(efi_hii_database*state,const efi_hii_ifr_store*store,uint8_t**out){
	uint8_t*data=malloc(store->size);
	if(!data)return EFI_OUT_OF_RESOURCES;
	uintn_t size=store->size;
	uint32_t attributes=0;
	efi_status status=efi_variable_get(state->domain,store->name,&store->guid,&attributes,&size,data);
	if(status==EFI_BUFFER_TOO_SMALL||(status==EFI_SUCCESS&&size!=store->size))status=EFI_BAD_BUFFER_SIZE;
	if(status==EFI_SUCCESS&&attributes!=store->attributes)status=EFI_ACCESS_DENIED;
	if(status!=EFI_SUCCESS){
		free(data);
		return status;
	}
	*out=data;
	return EFI_SUCCESS;
}

static efi_status append_number(efi_hii_config_buffer*buffer,uintn_t number){
	char16 text[sizeof(number)*2];
	size_t count=0;
	static const char16 digits[]=L"0123456789abcdef";
	do{
		text[ARRAY_SIZE(text)-++count]=digits[number&15];
		number>>=4;
	}while(number);
	return efi_hii_config_append(buffer,text+ARRAY_SIZE(text)-count,count);
}

static efi_status full_request(efi_hii_config_buffer*buffer,const char16*text,size_t start,size_t body,size_t size){
	efi_status status=efi_hii_config_append(buffer,text+start,body-start);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(buffer,L"&OFFSET=0&WIDTH=",16);
	if(status==EFI_SUCCESS)status=append_number(buffer,size);
	return status;
}

typedef struct variable_patch{
	const char16*text;
	const efi_hii_config_header*header;
}variable_patch;

static efi_status apply_variable(void*bytes,size_t size,void*context){
	variable_patch*patch=context;
	uint8_t*data=bytes;
	for(size_t at=patch->header->content;at<patch->header->end;){
		efi_hii_config_range range;
		efi_status status=efi_hii_config_range_read(patch->text,patch->header->end,at,true,&range);
		if(status!=EFI_SUCCESS)return status;
		if(range.offset>size||range.width>size-range.offset)return EFI_DEVICE_ERROR;
		for(size_t i=0;i<range.width;i++)data[range.offset+i]=efi_hii_config_value_byte(patch->text,&range,i);
		at=range.end;
	}
	return EFI_SUCCESS;
}

static efi_status process(
	efi_hii_database*state,const efi_hii_ifr_store*store,const char16*text,size_t start,const efi_hii_config_header*header,
	bool writing,efi_hii_config_buffer*result,size_t*error
){
	*error=start;
	uint8_t*data=NULL;
	efi_status status=writing?EFI_SUCCESS:read_variable(state,store,&data);
	if(status!=EFI_SUCCESS)return status;
	efi_hii_config_buffer request={0};
	if(!writing&&header->content==header->end){
		status=full_request(&request,text,start,header->body,store->size);
		if(status!=EFI_SUCCESS)goto done;
		efi_hii_config_header full={0};
		size_t local_error=0;
		status=efi_hii_config_header_read(request.text,request.units,0,&full,&local_error);
		if(status==EFI_SUCCESS)status=process(state,store,request.text,0,&full,false,result,&local_error);
		efi_hii_config_header_free(&full);
		if(status==EFI_SUCCESS)*error=header->end;
		goto done;
	}
	for(size_t at=header->content;at<header->end;){
		efi_hii_config_range range;
		*error=at;
		status=efi_hii_config_range_read(text,header->end,at,writing,&range);
		if(status!=EFI_SUCCESS)goto done;
		if(range.offset>store->size||range.width>store->size-range.offset){
			status=EFI_DEVICE_ERROR;
			goto done;
		}
		at=range.end;
	}
	if(writing){
		variable_patch patch={text,header};
		if(header->content<header->end)status=efi_variable_update(state->domain,store->name,&store->guid,store->attributes,store->size,apply_variable,&patch);
	}else{
		if(result->units)status=efi_hii_config_append(result,L"&",1);
		if(status==EFI_SUCCESS)status=efi_hii_config_append(result,text+start,header->body-start);
		for(size_t at=header->content;status==EFI_SUCCESS&&at<header->end;){
			efi_hii_config_range range;
			(void)efi_hii_config_range_read(text,header->end,at,false,&range);
			status=efi_hii_config_range_encode(result,text,&range,data,store->size);
			at=range.end;
		}
	}
	if(status==EFI_SUCCESS)*error=header->end;
done:
	free(request.text);
	free(data);
	return status;
}

efi_status efi_hii_config_variable(
	efi_hii_database*state,const char16*text,size_t start,const efi_hii_config_header*header,bool writing,
	efi_hii_config_buffer*result,size_t*error
){
	*error=start;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		size_t path_size=0;
		const uint8_t*path=efi_hii_config_record_path(record,&path_size);
		if(!path||path_size!=header->path_size||memcmp(path,header->path,path_size))continue;
		efi_hii_ifr ifr={0};
		efi_status status=efi_hii_ifr_parse(record->bytes,record->size,&ifr);
		if(status!=EFI_SUCCESS){
			efi_hii_ifr_free(&ifr);
			return status;
		}
		for(list*s=list_first(ifr.sets);s;s=list_next(s)){
			container_val(set,s,efi_hii_ifr_set,node);
			for(list*v=list_first(set->stores);v;v=list_next(v)){
				container_val(store,v,efi_hii_ifr_store,node);
				if(store->kind!=EFI_HII_VARSTORE_EFI||memcmp(&store->guid,&header->guid,sizeof(efi_guid))||wcscmp(store->name,header->name))continue;
				status=process(state,store,text,start,header,writing,result,error);
				efi_hii_ifr_free(&ifr);
				return status;
			}
		}
		efi_hii_ifr_free(&ifr);
	}
	return EFI_NOT_FOUND;
}

efi_status efi_hii_config_variable_write(
	efi_hii_database*state,const efi_hii_ifr_store*store,const char16*text,size_t units,
	const void*initial,size_t initial_size
){
	if(!state||!store||!text||!units||store->kind!=EFI_HII_VARSTORE_EFI||!store->name||!store->size)
		return EFI_INVALID_PARAMETER;
	efi_hii_config_header header={
		.guid=store->guid,
		.name=store->name,
		.end=units,
	};
	efi_hii_config_buffer result={0};
	size_t error=0;
	efi_status status=process(state,store,text,0,&header,true,&result,&error);
	if(status==EFI_NOT_FOUND){
		if(!initial||initial_size!=store->size)status=EFI_BAD_BUFFER_SIZE;
		else{
			uint8_t*copy=malloc(store->size);
			if(!copy)return EFI_OUT_OF_RESOURCES;
			memcpy(copy,initial,store->size);
			variable_patch patch={text,&header};
			status=apply_variable(copy,store->size,&patch);
			if(status==EFI_SUCCESS)
				status=efi_variable_set(state->domain,store->name,&store->guid,store->attributes,store->size,copy);
			crypto_memzero(copy,store->size);
			free(copy);
		}
	}
	if(result.text)crypto_memzero(result.text,result.units*sizeof(char16));
	free(result.text);
	return status;
}

static efi_status bytes_append(efi_hii_config_buffer*buffer,const uint8_t*bytes,size_t size){
	static const char16 digits[]=L"0123456789abcdef";
	for(size_t i=0;i<size;i++){
		char16 value[]={digits[bytes[i]>>4],digits[bytes[i]&15]};
		efi_status status=efi_hii_config_append(buffer,value,2);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}

efi_status efi_hii_config_header_build(efi_hii_config_buffer*buffer,const efi_hii_ifr_store*store,const uint8_t*path,size_t size){
	efi_status status=efi_hii_config_append(buffer,L"GUID=",5);
	if(status==EFI_SUCCESS)status=bytes_append(buffer,(const uint8_t*)&store->guid,sizeof(store->guid));
	if(status==EFI_SUCCESS)status=efi_hii_config_append(buffer,L"&NAME=",6);
	for(size_t i=0;status==EFI_SUCCESS&&store->name&&store->name[i];i++){
		uint8_t bytes[]={store->name[i]>>8,store->name[i]};
		status=bytes_append(buffer,bytes,sizeof(bytes));
	}
	if(status==EFI_SUCCESS)status=efi_hii_config_append(buffer,L"&PATH=",6);
	if(status==EFI_SUCCESS)status=bytes_append(buffer,path,size);
	return status;
}

efi_status efi_hii_config_variable_export(efi_hii_database*state,efi_hii_config_buffer*result,size_t*count){
	*count=0;
	for(list*l=list_first(state->lists);l;l=list_next(l)){
		container_val(record,l,efi_hii_list,node);
		if(!record->live)continue;
		uintn_t interface=0;
		if(record->driver&&efi_protocol_lookup(state->domain,record->driver,&gEfiHiiConfigAccessProtocolGuid,&interface)==EFI_SUCCESS)continue;
		size_t path_size=0;
		const uint8_t*path=efi_hii_config_record_path(record,&path_size);
		if(!path)continue;
		efi_hii_ifr ifr={0};
		efi_status status=efi_hii_ifr_parse(record->bytes,record->size,&ifr);
		if(status!=EFI_SUCCESS){
			efi_hii_ifr_free(&ifr);
			return status;
		}
		for(list*s=list_first(ifr.sets);status==EFI_SUCCESS&&s;s=list_next(s)){
			container_val(set,s,efi_hii_ifr_set,node);
			for(list*v=list_first(set->stores);status==EFI_SUCCESS&&v;v=list_next(v)){
				container_val(store,v,efi_hii_ifr_store,node);
				if(store->kind!=EFI_HII_VARSTORE_EFI)continue;
				efi_hii_config_buffer request={0};
				status=efi_hii_config_header_build(&request,store,path,path_size);
				if(status==EFI_SUCCESS)status=efi_hii_config_append(&request,L"&OFFSET=0&WIDTH=",16);
				if(status==EFI_SUCCESS)status=append_number(&request,store->size);
				efi_hii_config_header header={0};
				size_t error=0;
				if(status==EFI_SUCCESS)status=efi_hii_config_header_read(request.text,request.units,0,&header,&error);
				if(status==EFI_SUCCESS)status=process(state,store,request.text,0,&header,false,result,&error);
				efi_hii_config_header_free(&header);
				free(request.text);
				if(status==EFI_NOT_FOUND)status=EFI_SUCCESS;
				else if(status==EFI_SUCCESS)(*count)++;
			}
		}
		efi_hii_ifr_free(&ifr);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}
