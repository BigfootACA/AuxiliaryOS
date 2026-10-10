/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"edid-contract.h"

static efi_system_table*system;
static efi_edid_fixture_contract*contract;
static const efi_guid marker_guid=EFI_EDID_FIXTURE_GUID;
static const efi_guid override_guid=EFI_EDID_OVERRIDE_PROTOCOL_GUID;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static efi_edid_fixture_marker marker;
static efi_edid_override_protocol protocol;

void*memcpy(void*dest,const void*src,size_t size){
	volatile uint8_t*d=dest;
	const uint8_t*s=src;
	for(size_t i=0;i<size;i++)d[i]=s[i];
	return dest;
}

void*memset(void*dest,int value,size_t size){
	volatile uint8_t*d=dest;
	for(size_t i=0;i<size;i++)d[i]=(uint8_t)value;
	return dest;
}

static efi_status get_edid(efi_edid_override_protocol*this,efi_handle*child,uint32_t*attributes,uintn_t*size,uint8_t**edid){
	if(!contract||this!=&protocol||!child||*child!=contract->output||!attributes||!size||!edid){
		if(contract)contract->errors++;
		return EFI_INVALID_PARAMETER;
	}
	__atomic_add_fetch(&contract->calls,1,__ATOMIC_RELEASE);
	if(contract->mode==EFI_EDID_FIXTURE_UNSUPPORTED)return EFI_UNSUPPORTED;
	if(contract->mode==EFI_EDID_FIXTURE_FOREIGN){
		*attributes=0;
		*size=128;
		*edid=(void*)contract->foreign;
		return EFI_SUCCESS;
	}
	if(contract->mode==EFI_EDID_FIXTURE_FAULT)__asm__ volatile("mov x9,xzr; ldr xzr,[x9]":::"x9","memory");
	if(contract->mode==EFI_EDID_FIXTURE_DELAY){
		__atomic_store_n(&contract->entered,true,__ATOMIC_RELEASE);
		while(!__atomic_load_n(&contract->release,__ATOMIC_ACQUIRE))system->boot_services->stall(1000);
	}
	uint8_t*buffer=NULL;
	efi_status status=system->boot_services->alloc_pool(efi_bs_data,128,(void**)&buffer);
	if(status!=EFI_SUCCESS)return status;
	memset(buffer,0,128);
	for(unsigned i=1;i<7;i++)buffer[i]=255;
	buffer[12]=77;
	buffer[18]=1;
	buffer[19]=4;
	uint8_t sum=0;
	for(unsigned i=0;i<128;i++)sum+=buffer[i];
	buffer[127]=(uint8_t)-sum;
	if(contract->mode==EFI_EDID_FIXTURE_BAD_CHECKSUM)buffer[127]^=1;
	uint32_t crc=0;
	status=system->boot_services->calculate_crc32(buffer,128,&crc);
	if(status!=EFI_SUCCESS){
		(void)system->boot_services->free_pool(buffer);
		return status;
	}
	contract->allocated=(uintn_t)buffer;
	*attributes=contract->mode==EFI_EDID_FIXTURE_DONT_OVERRIDE?EFI_EDID_OVERRIDE_DONT_OVERRIDE:0;
	*size=128;
	*edid=buffer;
	return EFI_SUCCESS;
}

static efi_status unload(efi_handle image){
	if(!contract||image!=contract->driver)return EFI_INVALID_PARAMETER;
	return system->boot_services->uninstall_multiple_proto_interfaces(image,&override_guid,&protocol,&marker_guid,&marker,NULL);
}

efi_status efi_entry(efi_handle image,efi_system_table*table){
	system=table;
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	efi_loaded_image_protocol*loaded=NULL;
	if(system->boot_services->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded)return EFI_LOAD_ERROR;
	if(loaded->load_options_size!=sizeof(*contract)||!loaded->load_options)return EFI_LOAD_ERROR;
	contract=loaded->load_options;
	if(contract->signature!=EFI_EDID_FIXTURE_SIGNATURE||contract->system!=system||!contract->output)return EFI_COMPROMISED_DATA;
	contract->driver=image;
	protocol.get_edid=get_edid;
	marker=(efi_edid_fixture_marker){EFI_EDID_FIXTURE_SIGNATURE,contract};
	efi_status status=system->boot_services->install_multiple_proto_interfaces(&image,&override_guid,&protocol,&marker_guid,&marker,NULL);
	if(status==EFI_SUCCESS)loaded->unload=unload;
	return status;
}
