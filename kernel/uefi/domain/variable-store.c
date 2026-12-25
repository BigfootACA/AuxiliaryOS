/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-variable-store"
#include"domain-private.h"
#include"variable-store.h"
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/firmware/efi-variable.h>
#include<kernel/mm/memory.h>
#include<stdio.h>

#define EFI_VARIABLE_STORE_PATH_SIZE 1024U

static_assert(sizeof(efi_variable_store_header)==EFI_VARIABLE_STORE_HEADER_SIZE,"variable store header");

static uint32_t checksum_update(uint32_t value,const void*data,size_t size){
	const uint8_t*bytes=data;
	for(size_t i=0;i<size;i++){
		value^=bytes[i];
		value*=UINT32_C(0x01000193);
	}
	return value;
}

static uint32_t checksum(const void*data,size_t size){
	return checksum_update(UINT32_C(0x811c9dc5),data,size);
}

static uint32_t header_checksum(const efi_variable_store_header*header){
	efi_variable_store_header copy=*header;
	copy.header_checksum=0;
	return checksum(&copy,sizeof(copy));
}

static uint32_t record_checksum(const efi_variable_store_record*record,const void*name,size_t name_size,const void*data,size_t data_size){
	uint32_t value=checksum(record,offsetof(efi_variable_store_record,checksum));
	value=checksum_update(value,name,name_size);
	return checksum_update(value,data,data_size);
}

static bool bytes_zero(const void*data,size_t size){
	const uint8_t*bytes=data;
	for(size_t i=0;i<size;i++)if(bytes[i])return false;
	return true;
}

static bool name_valid(const char16*name,size_t name_size){
	if(name_size<2*sizeof(char16)||name_size%sizeof(char16))return false;
	size_t units=name_size/sizeof(char16);
	if(name[units-1])return false;
	for(size_t i=0;i+1<units;i++)if(!name[i])return false;
	return true;
}

static bool attributes_valid(uint32_t attributes){
	if(attributes&~EFI_VARIABLE_ATTRIBUTES_MASK)return false;
	if(!(attributes&EFI_VARIABLE_NON_VOLATILE)||!(attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS))return false;
	if((attributes&EFI_VARIABLE_RUNTIME_ACCESS)&&!(attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS))return false;
	if(attributes&(EFI_VARIABLE_APPEND_WRITE|EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS|
		EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS))return false;
	return true;
}

static size_t name_bytes(const char16*name){
	if(!name)return 0;
	for(size_t i=0;i<EFI_VARIABLE_NAME_MAX;i++)if(!name[i])return (i+1)*sizeof(char16);
	return 0;
}

static size_t variable_size(const efi_domain_variable*variable){
	return sizeof(*variable)+name_bytes(variable->item.name)+variable->item.len;
}

static void release_variable(efi_domain_variable*variable){
	free(variable->item.name);
	free(variable->item.data);
	free(variable);
}

static void release_list(list*variables){
	while(variables){
		container_val(variable,list_first(variables),efi_domain_variable,node);
		list_obj_strip(&variables,&variable->node);
		release_variable(variable);
	}
}

static size_t drop_nonvolatile(efi_domain*domain,size_t storage){
	for(list*l=list_first(domain->variables);l;){
		list*next=list_next(l);
		container_val(variable,l,efi_domain_variable,node);
		if(variable->item.attrs&EFI_VARIABLE_NON_VOLATILE){
			storage-=variable_size(variable);
			list_obj_strip(&domain->variables,&variable->node);
			release_variable(variable);
		}
		l=next;
	}
	return storage;
}

static int store_path(char*path,size_t capacity,const char*directory,const char*base,unsigned slot){
	int length=snprintf(path,capacity,"%s/%s.%u",directory,base,slot);
	return length>0&&(size_t)length<capacity?0:ENOSPC;
}

static int open_slot(file*root,const char*directory,const char*base,unsigned slot,file**output){
	char path[EFI_VARIABLE_STORE_PATH_SIZE];
	int r=store_path(path,sizeof(path),directory,base,slot);
	if(r)return r;
	*output=NULL;
	if((r=file_open(root,output,path,FILE_RW|FILE_CREATE))&&r!=ENOENT)return r;
	if(r==ENOENT){
		*output=NULL;
		return 0;
	}
	if((*output)->type!=FILE_NORMAL){
		file_unref(*output);
		*output=NULL;
		return EPROTO;
	}
	size_t size;
	if((r=file_get_size(*output,&size))||size>EFI_VARIABLE_STORE_HEADER_SIZE+EFI_VARIABLE_STORAGE_MAX){
		file_unref(*output);
		*output=NULL;
		return r?:EPROTO;
	}
	return 0;
}

static int parse_slot(file*input,list**output,size_t*used,uint64_t*generation){
	void*bytes=NULL;
	size_t size=0;
	int r=input?file_read_all(input,&bytes,&size):ENODATA;
	if(r==ENODATA){
		*output=NULL;
		*used=0;
		*generation=0;
		return 0;
	}
	if(r)return r;
	if(!size){
		free(bytes);
		*output=NULL;
		*used=0;
		*generation=0;
		return 0;
	}
	if(size<EFI_VARIABLE_STORE_HEADER_SIZE){
		free(bytes);
		return EPROTO;
	}
	efi_variable_store_header header;
	memcpy(&header,bytes,sizeof(header));
	if(
		header.magic!=EFI_VARIABLE_STORE_MAGIC||header.version!=EFI_VARIABLE_STORE_VERSION||
		header.reserved||!bytes_zero(header.trailer,sizeof(header.trailer))||!header.generation||
		header.header_checksum!=header_checksum(&header)||
		header.payload_checksum!=checksum(bytes+EFI_VARIABLE_STORE_HEADER_SIZE,size-EFI_VARIABLE_STORE_HEADER_SIZE)
	){
		free(bytes);
		return EPROTO;
	}
	*generation=header.generation;
	list*variables=NULL;
	size_t offset=EFI_VARIABLE_STORE_HEADER_SIZE,storage=0;
	r=EPROTO;
	while(offset<size){
		if(size-offset<sizeof(efi_variable_store_record))goto fail;
		efi_variable_store_record record;
		memcpy(&record,bytes+offset,sizeof(record));
		size_t name_size=record.name_bytes,data_size=record.data_bytes;
		if(
			record.magic!=EFI_VARIABLE_STORE_MAGIC||record.version!=EFI_VARIABLE_STORE_VERSION||
			record.reserved||!attributes_valid(record.attributes)||
			name_size<2*sizeof(char16)||name_size>EFI_VARIABLE_NAME_MAX*sizeof(char16)||
			name_size%sizeof(char16)||!data_size||data_size>EFI_VARIABLE_DATA_MAX||
			offset+sizeof(record)+name_size+data_size>size
		)goto fail;
		const char16*source_name=(const void*)(bytes+offset+sizeof(record));
		if(!name_valid(source_name,name_size)||record.checksum!=record_checksum(
			&record,bytes+offset+sizeof(record),name_size,
			bytes+offset+sizeof(record)+name_size,data_size
		))goto fail;
		size_t item_size=sizeof(efi_domain_variable)+name_size+data_size;
		if(storage>EFI_VARIABLE_STORAGE_MAX-item_size)goto fail;
		efi_domain_variable*variable=zalloc(sizeof(*variable));
		if(!variable){r=ENOMEM;goto fail;}
		variable->item.name=malloc(name_size);
		if(data_size)variable->item.data=malloc(data_size);
		if(!variable->item.name||(data_size&&!variable->item.data)){
			free(variable->item.name);
			free(variable->item.data);
			free(variable);
			r=ENOMEM;
			goto fail;
		}
		memcpy(variable->item.name,source_name,name_size);
		memcpy(variable->item.data,bytes+offset+sizeof(record)+name_size,data_size);
		variable->item.guid=record.guid;
		variable->item.attrs=record.attributes;
		variable->item.len=data_size;
		for(list*l=list_first(variables);l;l=list_next(l)){
			container_val(existing,l,efi_domain_variable,node);
			size_t existing_name=name_bytes(existing->item.name);
			if(
				existing_name==name_size&&!memcmp(&existing->item.guid,&record.guid,sizeof(record.guid))&&
				!memcmp(existing->item.name,source_name,name_size)
			){
				free(variable->item.name);
				free(variable->item.data);
				free(variable);
				goto fail;
			}
		}
		if(list_obj_add(&variables,&variable->node)){
			free(variable->item.name);
			free(variable->item.data);
			free(variable);
			r=ENOMEM;
			goto fail;
		}
		storage+=item_size;
		offset+=sizeof(record)+name_size+data_size;
	}
	free(bytes);
	*output=variables;
	*used=storage;
	return 0;
fail:
	free(bytes);
	release_list(variables);
	return r;
}

int efi_variable_store_open(efi_domain*domain,const char*directory,const char*base){
	if(!domain||!directory||!base)return EINVAL;
	if(domain->variable_store)return EEXIST;
	efi_variable_store*store=zalloc(sizeof(*store));
	if(!store)return ENOMEM;
	int r=file_open(NULL,&store->root,"/",FILE_READ|FILE_DIR);
	if(r)goto fail;
	r=file_open(store->root,&store->directory,directory,FILE_READ|FILE_DIR);
	if(r)goto fail;
	if((r=open_slot(store->root,directory,base,0,&store->slots[0].file))||
		(r=open_slot(store->root,directory,base,1,&store->slots[1].file)))goto fail;
	size_t directory_size=strlen(directory)+1,base_size=strlen(base)+1;
	store->directory_path=malloc(directory_size);
	store->base=malloc(base_size);
	if(!store->directory_path||!store->base){r=ENOMEM;goto fail;}
	memcpy(store->directory_path,directory,directory_size);
	memcpy(store->base,base,base_size);
	domain->variable_store=store;
	return 0;
fail:
	domain->variable_store=store;
	efi_variable_store_close(domain);
	return r;
}

void efi_variable_store_close(efi_domain*domain){
	if(!domain||!domain->variable_store)return;
	efi_variable_store*store=domain->variable_store;
	domain->variable_store=NULL;
	if(store->slots[0].file)file_unref(store->slots[0].file);
	if(store->slots[1].file)file_unref(store->slots[1].file);
	if(store->directory)file_unref(store->directory);
	if(store->root)file_unref(store->root);
	free(store->directory_path);
	free(store->base);
	free(store);
}

efi_status efi_variable_store_load(efi_domain*domain){
	if(!domain||!domain->variable_store)return EFI_INVALID_PARAMETER;
	efi_variable_store*store=domain->variable_store;
	list*variables[2]={0};
	size_t used[2]={0};
	uint64_t generation[2]={0};
	int error[2];
	for(unsigned i=0;i<EFI_VARIABLE_STORE_SLOT_COUNT;i++)
		error[i]=parse_slot(store->slots[i].file,&variables[i],&used[i],&generation[i]);
	unsigned selected=EFI_VARIABLE_STORE_SLOT_COUNT;
	bool corrupted=false;
	for(unsigned i=0;i<EFI_VARIABLE_STORE_SLOT_COUNT;i++){
		if(error[i]){
			corrupted=true;
			continue;
		}
		if(selected==EFI_VARIABLE_STORE_SLOT_COUNT||generation[i]>generation[selected])selected=i;
	}
	if(selected==EFI_VARIABLE_STORE_SLOT_COUNT){
		if(!corrupted){
			domain->variable_bytes=drop_nonvolatile(domain,domain->variable_bytes);
			store->active=0;
			store->generation=domain->variable_generation;
			return EFI_SUCCESS;
		}
		for(unsigned i=0;i<EFI_VARIABLE_STORE_SLOT_COUNT;i++)release_list(variables[i]);
		return EFI_COMPROMISED_DATA;
	}
	if(corrupted&&!generation[selected]){
		for(unsigned i=0;i<EFI_VARIABLE_STORE_SLOT_COUNT;i++)release_list(variables[i]);
		return EFI_COMPROMISED_DATA;
	}
	for(unsigned i=0;i<EFI_VARIABLE_STORE_SLOT_COUNT;i++)
		if(i!=selected)release_list(variables[i]);
	size_t storage=drop_nonvolatile(domain,domain->variable_bytes);
	while(variables[selected]){
		container_val(variable,list_first(variables[selected]),efi_domain_variable,node);
		list_obj_strip(&variables[selected],&variable->node);
		size_t name_size=name_bytes(variable->item.name);
		for(list*l=list_first(domain->variables);l;l=list_next(l)){
			container_val(existing,l,efi_domain_variable,node);
			if(memcmp(&existing->item.guid,&variable->item.guid,sizeof(existing->item.guid))||
				name_bytes(existing->item.name)!=name_size||
				memcmp(existing->item.name,variable->item.name,name_size))continue;
			storage-=variable_size(existing);
			list_obj_strip(&domain->variables,&existing->node);
			release_variable(existing);
			break;
		}
		(void)list_obj_add(&domain->variables,&variable->node);
		storage+=variable_size(variable);
	}
	domain->variable_bytes=storage;
	domain->variable_generation=MAX(domain->variable_generation,generation[selected]);
	store->active=selected;
	store->generation=domain->variable_generation;
	return EFI_SUCCESS;
}

static efi_status write_slot(efi_variable_store*store,unsigned slot,const void*bytes,size_t size){
	char name[EFI_VARIABLE_STORE_PATH_SIZE],temp_name[EFI_VARIABLE_STORE_PATH_SIZE];
	file*replacement=NULL,*old=store->slots[slot].file;
	const char*base;
	if(store_path(name,sizeof(name),store->directory_path,store->base,slot))return EFI_DEVICE_ERROR;
	int length=snprintf(temp_name,sizeof(temp_name),"%s.tmp",name);
	if(length<0||(size_t)length>=sizeof(temp_name))return EFI_DEVICE_ERROR;
	if(file_open(store->root,&replacement,temp_name,FILE_RW|FILE_CREATE))return EFI_DEVICE_ERROR;
	if(replacement->type!=FILE_NORMAL||file_truncate(replacement,0)||file_pwrite(replacement,0,bytes,size)||file_sync(replacement)){
		file_remove(replacement);
		file_unref(replacement);
		return EFI_DEVICE_ERROR;
	}
	if(!(base=strrchr(name,'/'))||!base[1]){
		file_remove(replacement);
		file_unref(replacement);
		return EFI_DEVICE_ERROR;
	}
	base++;
	if(file_rename(replacement,store->directory,base)){
		file_remove(replacement);
		file_unref(replacement);
		return EFI_DEVICE_ERROR;
	}
	int sync=file_sync(store->directory);
	if(old)file_unref(old);
	store->slots[slot].file=replacement;
	if(sync)log_warn("variable store directory sync failed: %s",strerror(sync));
	return EFI_SUCCESS;
}

efi_status efi_variable_store_commit(efi_domain*domain,uint64_t generation){
	if(!domain||!domain->variable_store)return EFI_INVALID_PARAMETER;
	efi_variable_store*store=domain->variable_store;
	size_t capacity=EFI_VARIABLE_STORAGE_MAX+EFI_VARIABLE_STORE_HEADER_SIZE;
	uint8_t*bytes=kvzalloc(capacity);
	if(!bytes)return EFI_OUT_OF_RESOURCES;
	size_t offset=EFI_VARIABLE_STORE_HEADER_SIZE,used=0;
	for(list*l=list_first(domain->variables);l;l=list_next(l)){
		container_val(variable,l,efi_domain_variable,node);
		size_t name_size=name_bytes(variable->item.name),data_size=variable->item.len;
		if(!name_size||!data_size){
			kvfree(bytes);
			return EFI_COMPROMISED_DATA;
		}
		if(!(variable->item.attrs&EFI_VARIABLE_NON_VOLATILE))continue;
		if(!attributes_valid(variable->item.attrs&~EFI_VARIABLE_APPEND_WRITE)){
			kvfree(bytes);
			return EFI_COMPROMISED_DATA;
		}
		efi_variable_store_record record={
			.magic=EFI_VARIABLE_STORE_MAGIC,
			.version=EFI_VARIABLE_STORE_VERSION,
			.attributes=variable->item.attrs&~EFI_VARIABLE_APPEND_WRITE,
			.name_bytes=name_size,
			.data_bytes=data_size,
			.guid=variable->item.guid
		};
		size_t payload=name_size+data_size;
		if(
			offset+sizeof(record)+payload>capacity||
			used>EFI_VARIABLE_STORAGE_MAX-(sizeof(*variable)+payload)
		){
			kvfree(bytes);
			return EFI_OUT_OF_RESOURCES;
		}
		record.checksum=record_checksum(&record,variable->item.name,name_size,variable->item.data,data_size);
		memcpy(bytes+offset,&record,sizeof(record));
		memcpy(bytes+offset+sizeof(record),variable->item.name,name_size);
		memcpy(bytes+offset+sizeof(record)+name_size,variable->item.data,data_size);
		offset+=sizeof(record)+payload;
		used+=sizeof(*variable)+payload;
	}
	efi_variable_store_header header={
		.magic=EFI_VARIABLE_STORE_MAGIC,
		.version=EFI_VARIABLE_STORE_VERSION,
		.generation=generation,
		.payload_checksum=checksum(bytes+EFI_VARIABLE_STORE_HEADER_SIZE,offset-EFI_VARIABLE_STORE_HEADER_SIZE),
	};
	header.header_checksum=header_checksum(&header);
	memcpy(bytes,&header,sizeof(header));
	unsigned slot=store->active^1;
	efi_status status=write_slot(store,slot,bytes,offset);
	kvfree(bytes);
	if(status!=EFI_SUCCESS)return status;
	store->active=slot;
	store->generation=generation;
	store->slots[slot].generation=generation;
	store->slots[slot].valid=true;
	return EFI_SUCCESS;
}
