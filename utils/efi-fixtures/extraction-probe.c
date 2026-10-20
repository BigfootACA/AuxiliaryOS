/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"extraction-contract.h"
#include<efi/protocols/device_path.h>

extern const uint8_t _binary_codec_reference_bin_start[],_binary_codec_reference_bin_end[];
extern const uint8_t _binary_codec_uefi_bin_start[],_binary_codec_uefi_bin_end[];
extern const uint8_t _binary_extract_crc_sec_start[],_binary_extract_crc_sec_end[];
extern const uint8_t _binary_extraction_driver_efi_start[],_binary_extraction_driver_efi_end[];

static efi_system_table*table;
static efi_boot_services*boot;
static const efi_guid control_guid=EFI_EXTRACT_CONTROL_GUID,custom_file=EFI_EXTRACT_CUSTOM_FILE_GUID;
#if !defined(EFI_EXTRACTION_FAULT)&&!defined(EFI_EXTRACTION_REMOVE)
static const efi_guid decompress_guid=EFI_DECOMPRESS_PROTOCOL_GUID,crc_guid=EFI_CRC32_GUIDED_SECTION_EXTRACTION_GUID;
static const efi_guid custom_guid=EFI_EXTRACT_CUSTOM_GUID;
static const efi_guid std_file=EFI_EXTRACT_STD_FILE_GUID,crc_file=EFI_EXTRACT_CRC_FILE_GUID;
static const efi_guid tiano_file=EFI_EXTRACT_TIANO_FILE_GUID;
#endif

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

#if !defined(EFI_EXTRACTION_FAULT)&&!defined(EFI_EXTRACTION_REMOVE)
static bool equal(const void*left,const void*right,size_t size){
	const uint8_t*a=left,*b=right;
	for(size_t i=0;i<size;i++)if(a[i]!=b[i])return false;
	return true;
}
#endif

static bool check(bool condition,const char16*description){
	if(condition)return true;
	table->con_stdout->output_string(table->con_stdout,L"EFI extraction probe failed: ");
	table->con_stdout->output_string(table->con_stdout,(char16*)description);
	table->con_stdout->output_string(table->con_stdout,L"\r\n");
	return false;
}

#if !defined(EFI_EXTRACTION_FAULT)&&!defined(EFI_EXTRACTION_REMOVE)
static bool builtin_protocols(void){
	efi_decompress_protocol*decoder=NULL;
	if(!check(boot->locate_proto(&decompress_guid,NULL,(void**)&decoder)==EFI_SUCCESS,L"locate standard Decompress protocol"))return false;
	uint32_t size=0,scratch_size=0;
	void*source=(void*)_binary_codec_uefi_bin_start;
	uint32_t source_size=_binary_codec_uefi_bin_end-_binary_codec_uefi_bin_start;
	size_t expected=_binary_codec_reference_bin_end-_binary_codec_reference_bin_start;
	if(!check(decoder->get_info(decoder,source,source_size,&size,&scratch_size)==EFI_SUCCESS&&size==expected&&scratch_size,
		L"GetInfo reads actual upstream UEFI-compressed data"))return false;
	void*destination=NULL,*scratch=NULL;
	if(!check(boot->alloc_pool(efi_bs_data,size+16,&destination)==EFI_SUCCESS&&
		boot->alloc_pool(efi_bs_data,scratch_size+16,&scratch)==EFI_SUCCESS,L"caller allocates all decode storage"))return false;
	memset(destination,0xa5,size+16);
	memset(scratch,0xa5,scratch_size+16);
	if(!check(decoder->decompress(decoder,source,source_size,destination,size,scratch,scratch_size)==EFI_SUCCESS&&
		equal(destination,_binary_codec_reference_bin_start,size),L"seven-argument Decompress matches the independent uncompressed file"))return false;
	for(unsigned i=0;i<16;i++)if(!check(((uint8_t*)destination)[size+i]==0xa5&&((uint8_t*)scratch)[scratch_size+i]==0xa5,
		L"caller destination and scratch guards remain intact"))return false;
	if(!check(decoder->decompress(decoder,source,source_size,destination,size-1,scratch,scratch_size)==EFI_INVALID_PARAMETER&&
		decoder->decompress(decoder,source,source_size,destination,size,scratch,scratch_size-1)==EFI_INVALID_PARAMETER,
		L"short destination and scratch are rejected"))return false;
	if(!check(decoder->get_info(decoder,source,1,&size,&scratch_size)==EFI_INVALID_PARAMETER,L"short source cannot supply sizes"))return false;
	if(!check(boot->free_pool(destination)==EFI_SUCCESS&&boot->free_pool(scratch)==EFI_SUCCESS,L"caller retains decode-buffer ownership"))return false;
	efi_guided_section_extraction_protocol*crc=NULL;
	if(!check(boot->locate_proto(&crc_guid,NULL,(void**)&crc)==EFI_SUCCESS,L"locate CRC32 GUID extraction"))return false;
	void*output=NULL;
	uintn_t output_size=0;
	uint32_t authentication=0;
	uint32_t signed_status=EFI_AUTH_STATUS_IMAGE_SIGNED|(EFI_AUTH_STATUS_IMAGE_SIGNED<<EFI_AUTH_STATUS_LOCAL_SHIFT);
	if(!check(crc->extract_section(crc,_binary_extract_crc_sec_start,&output,&output_size,&authentication)==EFI_SUCCESS&&
		output&&output_size&&authentication==signed_status,L"valid upstream CRC32 section reports matching local and aggregate status"))return false;
	if(!check(boot->free_pool(output)==EFI_SUCCESS,L"CRC output is a real Pool"))return false;
	uintn_t bytes=_binary_extract_crc_sec_end-_binary_extract_crc_sec_start;
	void*changed=NULL;
	if(!check(boot->alloc_pool(efi_bs_data,bytes,&changed)==EFI_SUCCESS,L"copy checksum fixture"))return false;
	memcpy(changed,_binary_extract_crc_sec_start,bytes);
	((uint8_t*)changed)[24]^=1;
	output=NULL;
	if(!check(
		crc->extract_section(crc,changed,&output,&output_size,&authentication)==EFI_SUCCESS&&
		(authentication&EFI_AUTH_STATUS_TEST_FAILED)&&(authentication&(EFI_AUTH_STATUS_TEST_FAILED<<EFI_AUTH_STATUS_LOCAL_SHIFT)),
		L"checksum failure is reported in both authentication fields"
	))return false;
	return check(boot->free_pool(output)==EFI_SUCCESS&&boot->free_pool(changed)==EFI_SUCCESS,L"release all direct protocol outputs");
}
#endif

static bool section(extraction_fixture_control*control,const efi_guid*file,uintn_t instance,efi_status expected,uint32_t*authentication){
	void*buffer=NULL;
	uintn_t size=0;
	efi_status status=control->volume->read_section(control->volume,file,EFI_SECTION_PE32,instance,&buffer,&size,authentication);
	if(!check(status==expected,L"ReadSection returns the required extraction status"))return false;
	if(expected!=EFI_SUCCESS)return check(!buffer,L"failed extraction does not publish a buffer");
	if(!check(size>2&&((uint8_t*)buffer)[0]=='M'&&((uint8_t*)buffer)[1]=='Z',L"extract the original real PE bytes"))return false;
	return check(boot->free_pool(buffer)==EFI_SUCCESS,L"returned section has caller-owned Pool lifetime");
}

#if !defined(EFI_EXTRACTION_FAULT)&&!defined(EFI_EXTRACTION_REMOVE)
static bool normal(extraction_fixture_control*control){
	uint32_t authentication=0;
	unsigned info=control->info_calls,decode=control->decode_calls;
	if(!section(control,&std_file,0,EFI_SUCCESS,&authentication))return false;
	if(!check(
		control->info_calls==info+1&&control->decode_calls==decode+1&&!authentication,
		L"standard extraction calls actual mutable codec methods once"
	))return false;
	info=control->info_calls;
	decode=control->decode_calls;
	unsigned crc=control->crc_calls;
	if(!section(control,&crc_file,1,EFI_SUCCESS,&authentication))return false;
	if(!check(control->crc_calls==crc+1&&control->info_calls==info+2&&control->decode_calls==decode+2,
		L"resumed nested search never repeats GUID or decoder side effects"))return false;
	if(!check(authentication==(EFI_AUTH_STATUS_IMAGE_SIGNED|(EFI_AUTH_STATUS_IMAGE_SIGNED<<EFI_AUTH_STATUS_LOCAL_SHIFT)),
		L"compression preserves the enclosing CRC authentication"))return false;
	unsigned tiano=control->tiano_calls;
	if(!section(control,&tiano_file,0,EFI_SUCCESS,&authentication)||!check(control->tiano_calls==tiano+1&&!authentication,
		L"actual Tiano GUID codec executes"))return false;
	efi_guided_section_extraction_protocol*selected=NULL;
	if(!check(boot->locate_proto(&custom_guid,NULL,(void**)&selected)==EFI_SUCCESS,L"query normal first-extractor selection"))return false;
	unsigned chosen=selected==control->custom[1]?1:0,calls[2]={control->custom_calls[0],control->custom_calls[1]};
	if(!section(control,&custom_file,0,EFI_SUCCESS,&authentication))return false;
	if(!check(control->custom_calls[chosen]==calls[chosen]+1&&control->custom_calls[chosen^1]==calls[chosen^1],
		L"GUID selection follows the same order as LocateProtocol"))return false;
	control->mode=EXTRACTION_NESTED;
	if(!section(control,&custom_file,0,EFI_SUCCESS,&authentication)||!check(control->action_status==EFI_SUCCESS,
		L"an unlocked resident extractor can recursively read another compressed FV section"))return false;
	control->mode=EXTRACTION_UNLOAD;
	if(!section(control,&custom_file,0,EFI_SUCCESS,&authentication)||!check(control->action_status==EFI_ACCESS_DENIED,
		L"active resident extractor cannot unload itself"))return false;
	static const struct{
		extraction_fixture_mode mode;
		efi_status status;
	}invalid[]={
		{EXTRACTION_BAD_POOL,EFI_INVALID_PARAMETER},
		{EXTRACTION_BAD_SIZE,EFI_INVALID_PARAMETER},
		{EXTRACTION_BAD_AUTH,EFI_PROTOCOL_ERROR},
	};
	for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);i++){
		control->mode=invalid[i].mode;
		if(!section(control,&custom_file,0,invalid[i].status,&authentication))return false;
	}
	control->mode=EXTRACTION_UNINSTALL;
	if(!section(control,&custom_file,0,EFI_MEDIA_CHANGED,&authentication)||!check(!control->action_status,L"extractor self-uninstalls"))return false;
	unsigned changed=control->changed;
	control->custom_handles[changed]=NULL;
	if(!check(boot->install_proto_interface(&control->custom_handles[changed],&custom_guid,efi_native_interface,control->custom[changed])==EFI_SUCCESS,
		L"republish the removed extractor on a new live Handle"))return false;
	control->mode=EXTRACTION_REINSTALL;
	if(!section(control,&custom_file,0,EFI_MEDIA_CHANGED,&authentication)||
		!check(!control->action_status,L"extractor replaces its own interface"))return false;
	changed=control->changed;
	if(!check(boot->reinstall_proto_interface(control->custom_handles[changed],&custom_guid,&control->replacement,control->custom[changed])==EFI_SUCCESS,
		L"restore the replaced extractor"))return false;
	control->mode=EXTRACTION_NORMAL;
	return section(control,&custom_file,0,EFI_SUCCESS,&authentication);
}

static bool load_compressed_child(efi_handle parent,extraction_fixture_control*control){
	static const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID,loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_device_path_protocol*device=NULL;
	if(!check(boot->handle_proto(control->volume_handle,&path_guid,(void**)&device)==EFI_SUCCESS,L"get the actual FV DevicePath"))return false;
	size_t prefix=0;
	while(device->type!=DEVICE_PATH_TYPE_END){
		if(device->length<sizeof(*device)||device->length>512||prefix>512U-device->length)return false;
		prefix+=device->length;
		device=(void*)((uint8_t*)device+device->length);
	}
	uint8_t*path=NULL;
	if(boot->alloc_pool(efi_bs_data,prefix+sizeof(media_fw_vol_filepath_device_path)+sizeof(*device),(void**)&path)!=EFI_SUCCESS)return false;
	memcpy(path,(uint8_t*)device-prefix,prefix);
	media_fw_vol_filepath_device_path file={
		.header={MEDIA_DEVICE_PATH,MEDIA_PIWG_FW_FILE_DP,sizeof(file)},
		.fv_file_name=crc_file,
	};
	memcpy(path+prefix,&file,sizeof(file));
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	memcpy(path+prefix+sizeof(file),&end,sizeof(end));
	efi_handle child=NULL;
	efi_status status=boot->load_image(false,parent,(void*)path,NULL,0,&child);
	(void)boot->free_pool(path);
	if(!check(status==EFI_SUCCESS&&child,L"LoadImage traverses real CRC and standard decompressor callbacks"))return false;
	efi_loaded_image_protocol*loaded=NULL;
	if(!check(boot->handle_proto(child,&loaded_guid,(void**)&loaded)==EFI_SUCCESS&&loaded->device_handle==control->volume_handle,
		L"compressed image retains the real FV device"))return false;
	return check(boot->start_image(child,NULL,NULL)==EFI_SUCCESS,L"the compressed real PE child executes and returns successfully");
}
#endif

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	table=system;
	boot=system->boot_services;
#if !defined(EFI_EXTRACTION_FAULT)&&!defined(EFI_EXTRACTION_REMOVE)
	if(!builtin_protocols())return EFI_COMPROMISED_DATA;
#endif
	efi_handle driver=NULL;
	uintn_t size=_binary_extraction_driver_efi_end-_binary_extraction_driver_efi_start;
	if(!check(boot->load_image(false,image,NULL,(void*)_binary_extraction_driver_efi_start,size,&driver)==EFI_SUCCESS&&
		boot->start_image(driver,NULL,NULL)==EFI_SUCCESS,L"load and start an independent real resident extraction driver"))return EFI_LOAD_ERROR;
	extraction_fixture_control*control=NULL;
	if(!check(boot->handle_proto(driver,&control_guid,(void**)&control)==EFI_SUCCESS&&control,L"resident driver publishes its live control interface"))
		return EFI_PROTOCOL_ERROR;
#ifdef EFI_EXTRACTION_FAULT
	control->mode=EXTRACTION_INPUT_FAULT;
	uint32_t authentication=0;
	(void)section(control,&custom_file,0,EFI_SUCCESS,&authentication);
	return EFI_ABORTED;
#elif defined(EFI_EXTRACTION_REMOVE)
	control->mode=EXTRACTION_REMOVE_VOLUME;
	uint32_t authentication=0;
	if(!section(control,&custom_file,0,EFI_NO_MEDIA,&authentication)||!check(control->removal_status==EFI_SUCCESS,
		L"kernel removed the actual volume while its immutable source snapshot remained pinned"))return EFI_COMPROMISED_DATA;
	if(!check(boot->unload_image(driver)==EFI_SUCCESS,L"unload extractor after the removed-volume operation releases its pin"))return EFI_DEVICE_ERROR;
	return table->con_stdout->output_string(table->con_stdout,L"EFI extraction concurrent volume removal passed\r\n");
#else
	if(!normal(control))return EFI_COMPROMISED_DATA;
	if(!load_compressed_child(image,control))return EFI_LOAD_ERROR;
	if(!check(boot->unload_image(driver)==EFI_SUCCESS,L"resident extractor unloads after all operation pins are released"))return EFI_DEVICE_ERROR;
	return table->con_stdout->output_string(table->con_stdout,L"EFI extraction protocols and resident callbacks passed\r\n");
#endif
}
