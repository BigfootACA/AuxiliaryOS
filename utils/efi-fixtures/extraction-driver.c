/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"extraction-contract.h"

static efi_boot_services*boot;
static extraction_fixture_control control;
static efi_decompress_protocol*decompress;
static efi_decompress_protocol original_decompress;
static efi_guided_section_extraction_protocol*crc,*tiano;
static efi_extract_guided_section original_crc,original_tiano;
static efi_guided_section_extraction_protocol custom[2];
static const efi_guid decompress_guid=EFI_DECOMPRESS_PROTOCOL_GUID,crc_guid=EFI_CRC32_GUIDED_SECTION_EXTRACTION_GUID;
static const efi_guid tiano_guid=EFI_TIANO_CUSTOM_DECOMPRESS_GUID,custom_guid=EFI_EXTRACT_CUSTOM_GUID;
static const efi_guid control_guid=EFI_EXTRACT_CONTROL_GUID,fv_guid=EFI_FIRMWARE_VOLUME2_PROTOCOL_GUID;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID,std_file=EFI_EXTRACT_STD_FILE_GUID;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

static efi_status efiapi get_info(efi_decompress_protocol*this,void*source,uint32_t size,uint32_t*destination,uint32_t*scratch){
	control.info_calls++;
	return original_decompress.get_info(this,source,size,destination,scratch);
}

static efi_status efiapi decode(
	efi_decompress_protocol*this,void*source,uint32_t size,void*destination,uint32_t capacity,void*scratch,uint32_t scratch_size
){
	control.decode_calls++;
	return original_decompress.decompress(this,source,size,destination,capacity,scratch,scratch_size);
}

static efi_status efiapi crc_extract(
	const efi_guided_section_extraction_protocol*this,const void*input,void**output,uintn_t*size,uint32_t*authentication
){
	control.crc_calls++;
	return original_crc(this,input,output,size,authentication);
}

static efi_status efiapi tiano_extract(
	const efi_guided_section_extraction_protocol*this,const void*input,void**output,uintn_t*size,uint32_t*authentication
){
	control.tiano_calls++;
	return original_tiano(this,input,output,size,authentication);
}

static efi_status efiapi custom_extract(
	const efi_guided_section_extraction_protocol*this,const void*input,void**output,uintn_t*size,uint32_t*authentication
){
	unsigned index=this==&custom[1]?1:0;
	if(this!=&custom[index])return EFI_INVALID_PARAMETER;
	control.custom_calls[index]++;
	if(control.mode==EXTRACTION_INPUT_FAULT)((volatile uint8_t*)input)[0]^=1;
	if(control.mode==EXTRACTION_REMOVE_VOLUME){
		__atomic_store_n(&control.phase,1,__ATOMIC_RELEASE);
		for(unsigned wait=0;wait<10000&&__atomic_load_n(&control.phase,__ATOMIC_ACQUIRE)!=2;wait++)(void)boot->stall(1000);
		if(__atomic_load_n(&control.phase,__ATOMIC_ACQUIRE)!=2)return EFI_TIMEOUT;
	}
	const uint8_t*bytes=input;
	uintn_t total=(uintn_t)bytes[0]|(uintn_t)bytes[1]<<8|(uintn_t)bytes[2]<<16;
	uint16_t offset=0;
	memcpy(&offset,bytes+20,sizeof(offset));
	if(total<offset)return EFI_INVALID_PARAMETER;
	if(control.mode==EXTRACTION_BAD_POOL){
		*output=control.volume;
		*size=32;
		return EFI_SUCCESS;
	}
	*size=total-offset;
	efi_status status=boot->alloc_pool(efi_bs_data,*size,output);
	if(status!=EFI_SUCCESS)return status;
	memcpy(*output,bytes+offset,*size);
	*authentication=EFI_AUTH_STATUS_IMAGE_SIGNED|(EFI_AUTH_STATUS_IMAGE_SIGNED<<EFI_AUTH_STATUS_LOCAL_SHIFT);
	if(control.mode==EXTRACTION_BAD_SIZE)*size=UINTN_MAX;
	if(control.mode==EXTRACTION_BAD_AUTH)*authentication=UINT32_C(0x80000000);
	if(control.mode==EXTRACTION_NESTED&&!control.nested){
		control.nested=true;
		void*inner=NULL;
		uintn_t inner_size=0;
		uint32_t inner_auth=0;
		control.action_status=control.volume->read_section(control.volume,&std_file,EFI_SECTION_PE32,0,&inner,&inner_size,&inner_auth);
		if(control.action_status==EFI_SUCCESS)(void)boot->free_pool(inner);
		control.nested=false;
	}
	if(control.mode==EXTRACTION_UNLOAD)control.action_status=boot->unload_image(control.image);
	if(control.mode==EXTRACTION_UNINSTALL){
		control.changed=index;
		control.action_status=boot->uninstall_proto_interface(control.custom_handles[index],&custom_guid,(void*)this);
	}
	if(control.mode==EXTRACTION_REINSTALL){
		control.changed=index;
		control.replacement=*this;
		control.action_status=boot->reinstall_proto_interface(control.custom_handles[index],&custom_guid,(void*)this,&control.replacement);
	}
	return EFI_SUCCESS;
}

static efi_status efiapi unload(efi_handle image){
	if(image!=control.image)return EFI_INVALID_PARAMETER;
	for(unsigned i=0;i<2;i++){
		efi_status status=boot->uninstall_proto_interface(control.custom_handles[i],&custom_guid,&custom[i]);
		if(status!=EFI_SUCCESS)return status;
	}
	efi_status status=boot->uninstall_proto_interface(image,&control_guid,&control);
	if(status!=EFI_SUCCESS)return status;
	*decompress=original_decompress;
	crc->extract_section=original_crc;
	tiano->extract_section=original_tiano;
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_INVALID_PARAMETER;
	boot=system->boot_services;
	control.image=image;
	efi_status status=boot->locate_proto(&decompress_guid,NULL,(void**)&decompress);
	if(status!=EFI_SUCCESS)return status;
	status=boot->locate_proto(&crc_guid,NULL,(void**)&crc);
	if(status!=EFI_SUCCESS)return status;
	status=boot->locate_proto(&tiano_guid,NULL,(void**)&tiano);
	if(status!=EFI_SUCCESS)return status;
	status=boot->locate_proto(&fv_guid,NULL,(void**)&control.volume);
	if(status!=EFI_SUCCESS)return status;
	efi_handle*handles=NULL;
	uintn_t count=0;
	status=boot->locate_handle_buffer(search_by_protocol,&fv_guid,NULL,&count,&handles);
	if(status!=EFI_SUCCESS)return status;
	if(count!=1){
		(void)boot->free_pool(handles);
		return EFI_INVALID_PARAMETER;
	}
	control.volume_handle=handles[0];
	(void)boot->free_pool(handles);
	for(unsigned i=0;i<2;i++){
		custom[i].extract_section=custom_extract;
		control.custom[i]=&custom[i];
		status=boot->install_proto_interface(&control.custom_handles[i],&custom_guid,efi_native_interface,&custom[i]);
		if(status!=EFI_SUCCESS)return status;
	}
	status=boot->install_proto_interface(&image,&control_guid,efi_native_interface,&control);
	if(status!=EFI_SUCCESS)return status;
	efi_loaded_image_protocol*loaded=NULL;
	status=boot->handle_proto(image,&loaded_guid,(void**)&loaded);
	if(status!=EFI_SUCCESS)return status;
	loaded->unload=unload;
	original_decompress=*decompress;
	original_crc=crc->extract_section;
	original_tiano=tiano->extract_section;
	decompress->get_info=get_info;
	decompress->decompress=decode;
	crc->extract_section=crc_extract;
	tiano->extract_section=tiano_extract;
	return EFI_SUCCESS;
}
