/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"load-source-contract.h"
#include<limits.h>

extern const uint8_t _binary_load_source_child_efi_start[],_binary_load_source_child_efi_end[];

typedef struct __attribute__((packed)) source_device_path{
	vendor_device_path vendor;
	uint32_t id;
	efi_device_path_protocol end;
}source_device_path;

typedef struct __attribute__((packed)) source_full_path{
	vendor_device_path vendor;
	uint32_t id;
	efi_device_path_protocol file;
	char16 name[13];
	efi_device_path_protocol end;
}source_full_path;

static efi_boot_services*boot;
static efi_system_table*table;
static efi_handle parent,fs_device,load_device;
static const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
static const efi_guid fs_guid=EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
static const efi_guid load_guid=EFI_LOAD_FILE_PROTOCOL_GUID;
static const efi_guid load2_guid=EFI_LOAD_FILE2_PROTOCOL_GUID;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid info_guid=EFI_FILE_INFO_ID;
static const efi_guid vendor_guid=EFI_SOURCE_FIXTURE_GUID;
static source_device_path fs_path,load_path,changed_path;
static source_full_path full;
static efi_source_fixture_mode fs_mode,load_mode,load2_mode;
static unsigned fs_opens,fs_reads,fs_closes,load_calls,load2_calls,errors;
static uintn_t position;
static bool observed_policy;
static efi_file_protocol root,file;
static efi_simple_file_system_protocol filesystem;
static efi_load_file_protocol load,load2;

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

static bool equal(const void*a,const void*b,uintn_t size){
	const uint8_t*x=a,*y=b;
	for(uintn_t i=0;i<size;i++)if(x[i]!=y[i])return false;
	return true;
}

static uintn_t payload_size(void){
	return (uintn_t)(_binary_load_source_child_efi_end-_binary_load_source_child_efi_start);
}

static uintn_t file_size(void){
	return fs_mode==EFI_SOURCE_LARGE?EFI_SOURCE_LARGE_BYTES:payload_size();
}

static bool check(bool condition,const char16*description){
	if(condition)return true;
	table->con_stdout->output_string(table->con_stdout,L"EFI load source probe failed: ");
	table->con_stdout->output_string(table->con_stdout,(char16*)description);
	table->con_stdout->output_string(table->con_stdout,L"\r\n");
	return false;
}

static efi_status close_file(efi_file_protocol*this){
	if(this!=&file&&this!=&root)return EFI_INVALID_PARAMETER;
	fs_closes++;
	return EFI_SUCCESS;
}

static efi_status open_volume(efi_simple_file_system_protocol*this,efi_file_protocol**out){
	if(this!=&filesystem||!out)return EFI_INVALID_PARAMETER;
	fs_opens++;
	if(fs_mode==EFI_SOURCE_NOT_READY)return EFI_NOT_READY;
	if(fs_mode==EFI_SOURCE_UNSUPPORTED)return EFI_UNSUPPORTED;
	*out=fs_mode==EFI_SOURCE_BAD_HANDLE?(void*)1:&root;
	return EFI_SUCCESS;
}

static efi_status open_file(efi_file_protocol*this,efi_file_protocol**out,char16*name,uint64_t mode,uint64_t attributes){
	static const char16 wanted[]=L"\\payload.efi";
	if(this!=&root||!out||!name||mode!=EFI_FILE_MODE_READ||attributes||!equal(name,wanted,sizeof(wanted))){
		errors++;
		return EFI_INVALID_PARAMETER;
	}
	position=0;
	*out=&file;
	return EFI_SUCCESS;
}

static efi_status get_info(efi_file_protocol*this,const efi_guid*guid,uintn_t*size,void*buffer){
	if(this!=&file||!guid||!equal(guid,&info_guid,sizeof(*guid))||!size)return EFI_INVALID_PARAMETER;
	uintn_t needed=sizeof(efi_file_info)+sizeof(char16);
	if(!buffer||*size<needed){
		*size=needed;
		return EFI_BUFFER_TOO_SMALL;
	}
	memset(buffer,0,needed);
	efi_file_info*info=buffer;
	info->size=needed;
	info->file_size=file_size();
	*size=needed;
	return EFI_SUCCESS;
}

static efi_status read_file(efi_file_protocol*this,uintn_t*size,void*buffer){
	if(this!=&file||!size||!buffer)return EFI_INVALID_PARAMETER;
	fs_reads++;
	if(fs_mode==EFI_SOURCE_BAD_COUNT){
		(*size)++;
		return EFI_SUCCESS;
	}
	if(fs_mode==EFI_SOURCE_SHORT_READ){
		*size=0;
		return EFI_SUCCESS;
	}
	uintn_t count=file_size()-position;
	if(count>*size)count=*size;
	if(fs_mode==EFI_SOURCE_LARGE){
		memset(buffer,0,count);
		uintn_t prefix=position<payload_size()?MIN(count,payload_size()-position):0;
		if(prefix)memcpy(buffer,_binary_load_source_child_efi_start+position,prefix);
		position+=count;
		*size=count;
		return EFI_SUCCESS;
	}
	if(count>512)count=512;
	memcpy(buffer,_binary_load_source_child_efi_start+position,count);
	position+=count;
	*size=count;
	uint32_t crc=0;
	return boot->calculate_crc32(buffer,count,&crc);
}

static efi_status load_file(efi_load_file_protocol*this,efi_device_path_protocol*path,bool policy,uintn_t*size,void*buffer){
	if((this!=&load&&this!=&load2)||!path||!size)return EFI_INVALID_PARAMETER;
	efi_source_fixture_mode mode=this==&load?load_mode:load2_mode;
	if(this==&load)load_calls++;
	else load2_calls++;
	observed_policy=policy;
	if(this==&load2&&policy){
		errors++;
		return EFI_UNSUPPORTED;
	}
	if(path->type!=MEDIA_DEVICE_PATH&&path->type!=DEVICE_PATH_TYPE_END){
		errors++;
		return EFI_INVALID_PARAMETER;
	}
	if(mode==EFI_SOURCE_UNSUPPORTED)return EFI_UNSUPPORTED;
	if(mode==EFI_SOURCE_FAULT)__asm__ volatile("mov x9,xzr; ldr xzr,[x9]":::"x9","memory");
	if(mode==EFI_SOURCE_TOO_LARGE){
		*size=UINTN_MAX;
		return EFI_BUFFER_TOO_SMALL;
	}
	uintn_t required=payload_size();
	if(mode==EFI_SOURCE_GROW_VALID&&!buffer)required/=2;
	if(!buffer||*size<required){
		*size=mode==EFI_SOURCE_GROW?required/2:required;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(mode==EFI_SOURCE_BAD_COUNT){
		(*size)++;
		return EFI_SUCCESS;
	}
	memcpy(buffer,_binary_load_source_child_efi_start,required);
	*size=required;
	if(mode==EFI_SOURCE_UPDATE_PATH){
		efi_status status=boot->reinstall_proto_interface(load_device,&path_guid,&load_path,&changed_path);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}

static void prepare_path(uint32_t id){
	full.vendor=(vendor_device_path){{HARDWARE_DEVICE_PATH,HW_VENDOR_DP,sizeof(vendor_device_path)+sizeof(id)},vendor_guid};
	full.id=id;
	full.file=(efi_device_path_protocol){MEDIA_DEVICE_PATH,MEDIA_FILEPATH_DP,sizeof(full.file)+sizeof(full.name)};
	static const char16 name[]=L"\\payload.efi";
	memcpy(full.name,name,sizeof(name));
	full.end=(efi_device_path_protocol){DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(full.end)};
}

static bool run(bool policy,efi_handle device,bool memory){
	efi_handle image=NULL;
	efi_status status=boot->load_image(policy,parent,(void*)&full,memory?(void*)_binary_load_source_child_efi_start:NULL,
		memory?payload_size():0,&image);
	if(!check(status==EFI_SUCCESS&&image,L"LoadImage through actual published protocol"))return false;
	efi_loaded_image_protocol*loaded=NULL;
	if(!check(boot->handle_proto(image,&loaded_guid,(void**)&loaded)==EFI_SUCCESS&&loaded,L"LoadedImage metadata"))return false;
	if(!memory&&load_mode==EFI_SOURCE_UPDATE_PATH){
		efi_device_path_protocol*path=NULL;
		static const efi_guid image_path_guid=EFI_LOADED_IMAGE_DEVICE_PATH_PROTOCOL_GUID;
		if(!check(boot->handle_proto(image,&image_path_guid,(void**)&path)==EFI_SUCCESS&&path&&
			equal(path,&changed_path,offsetof(source_device_path,end)),L"loaded full path follows the updated LoadFile device prefix"))return false;
	}
	efi_source_child_contract contract={EFI_SOURCE_CONTRACT_SIGNATURE,parent,device,(void*)&full.file,sizeof(full)-offsetof(source_full_path,file),0};
	loaded->load_options=&contract;
	loaded->load_options_size=sizeof(contract);
	status=boot->start_image(image,NULL,NULL);
	return check(status==EFI_WARN_STALE_DATA&&contract.entries==1,L"loaded child executes with matching device and path suffix");
}

static bool expect(bool policy,efi_status expected){
	efi_handle image=(void*)UINTN_MAX;
	efi_status status=boot->load_image(policy,parent,(void*)&full,NULL,0,&image);
	if(status==EFI_SUCCESS)(void)boot->unload_image(image);
	return check(status==expected&&image==(void*)UINTN_MAX,L"failed source preserves caller output handle");
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	parent=image;
	table=system;
	boot=system->boot_services;
	prepare_path(1);
	fs_path=(source_device_path){full.vendor,1,full.end};
	load_path=(source_device_path){full.vendor,2,full.end};
	changed_path=(source_device_path){full.vendor,3,full.end};
	root=(efi_file_protocol){.revision=EFI_FILE_PROTOCOL_REVISION1,.open=open_file,.close=close_file};
	file=(efi_file_protocol){.revision=EFI_FILE_PROTOCOL_REVISION1,.close=close_file,.read=read_file,.get_info=get_info};
	filesystem=(efi_simple_file_system_protocol){EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_REVISION1,open_volume};
	load.load_file=load2.load_file=load_file;
	if(boot->install_multiple_proto_interfaces(&fs_device,&path_guid,&fs_path,&fs_guid,&filesystem,NULL)!=EFI_SUCCESS||
		boot->install_multiple_proto_interfaces(&load_device,&path_guid,&load_path,&load_guid,&load,&load2_guid,&load2,NULL)!=EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
#ifdef EFI_SOURCE_PROBE_FAULT
	prepare_path(2);
	load2_mode=EFI_SOURCE_FAULT;
	(void)boot->load_image(false,parent,(void*)&full,NULL,0,&image);
	return EFI_COMPROMISED_DATA;
#else
	if(!run(false,fs_device,false)||!check(fs_opens==1&&fs_reads>1&&fs_closes==2,L"SFS open, partial read and both closes"))goto failed;
	fs_mode=EFI_SOURCE_NOT_READY;
	if(!expect(false,EFI_NOT_READY))goto failed;
	fs_mode=EFI_SOURCE_SHORT_READ;
	if(!expect(false,EFI_LOAD_ERROR)||!check(fs_closes==4,L"early EOF closes both File handles"))goto failed;
	fs_mode=EFI_SOURCE_BAD_COUNT;
	if(!expect(false,EFI_LOAD_ERROR))goto failed;
	fs_mode=EFI_SOURCE_BAD_HANDLE;
	if(!expect(false,EFI_INVALID_PARAMETER))goto failed;
	fs_mode=EFI_SOURCE_LARGE;
	unsigned large_reads=fs_reads;
	if(!run(false,fs_device,false)||
		!check(fs_reads==large_reads+1,
			L"a 36,325,888-byte file loads through one large source buffer"))goto failed;
	fs_mode=EFI_SOURCE_VALID;
	prepare_path(2);
	if(!run(false,load_device,false)||!check(load2_calls==2&&!load_calls&&!observed_policy,L"non-boot load prefers LoadFile2 with five arguments"))goto failed;
	if(!run(true,load_device,false)||!check(load_calls==2&&load2_calls==2&&observed_policy,L"boot policy uses LoadFile and bypasses LoadFile2"))goto failed;
	load2_mode=EFI_SOURCE_UNSUPPORTED;
	if(!run(false,load_device,false)||!check(load_calls==4,L"unsupported LoadFile2 falls back to LoadFile"))goto failed;
	load2_mode=EFI_SOURCE_TOO_LARGE;
	if(!expect(false,EFI_OUT_OF_RESOURCES))goto failed;
	load2_mode=EFI_SOURCE_BAD_COUNT;
	if(!expect(false,EFI_LOAD_ERROR))goto failed;
	load2_mode=EFI_SOURCE_GROW;
	if(!expect(false,EFI_BAD_BUFFER_SIZE))goto failed;
	load2_mode=EFI_SOURCE_GROW_VALID;
	if(!run(false,load_device,false))goto failed;
	efi_handle rejected=(void*)UINTN_MAX;
	if(!check(boot->load_image(false,parent,(void*)&full,NULL,0,(void*)1)==EFI_INVALID_PARAMETER,
		L"unmapped output cannot invoke source protocols"))goto failed;
	if(!check(boot->load_image(false,(void*)1,(void*)&full,NULL,0,&rejected)==EFI_INVALID_PARAMETER&&rejected==(void*)UINTN_MAX,
		L"invalid parent preserves handle output"))goto failed;
	efi_load_file saved=load2.load_file;
	load2.load_file=(void*)1;
	if(!expect(false,EFI_INVALID_PARAMETER))goto failed;
	load2.load_file=saved;
	unsigned calls=load_calls+load2_calls;
	if(!run(true,load_device,true)||!check(calls==load_calls+load2_calls,L"SourceBuffer bypasses I/O and resolves any matching DevicePath handle"))goto failed;
	load_mode=EFI_SOURCE_UPDATE_PATH;
	if(!run(true,load_device,false)||!check(!errors,L"LoadFile can update its device path while retaining the original suffix"))goto failed;
	if(boot->uninstall_multiple_proto_interfaces(fs_device,&path_guid,&fs_path,&fs_guid,&filesystem,NULL)!=EFI_SUCCESS||
		boot->uninstall_multiple_proto_interfaces(load_device,&path_guid,&changed_path,&load_guid,&load,&load2_guid,&load2,NULL)!=EFI_SUCCESS)goto failed;
	return table->con_stdout->output_string(table->con_stdout,L"EFI protocol image source probe passed\r\n");
failed:
	return EFI_COMPROMISED_DATA;
#endif
}
