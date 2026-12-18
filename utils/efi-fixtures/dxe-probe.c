/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dxe-contract.h"

extern const uint8_t _binary_dxe_root_fv_start[],_binary_dxe_root_fv_end[];
static const efi_guid dxe_guid=EFI_DXE_SERVICES_TABLE_GUID;
static const efi_guid control_guid=DXE_CONTROL_GUID;
static const efi_guid token_guid=DXE_TOKEN_GUID;
static const efi_guid security_guid=EFI_SECURITY_ARCH_PROTOCOL_GUID;
static const efi_guid dispatch_guid={0x7081e22f,0xcac6,0x4053,{0x94,0x68,0x67,0x57,0x82,0xcf,0x88,0xe5}};
static const efi_guid global_guid={0x8be4df61,0x93ca,0x11d2,{0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c}};
static efi_system_table*table;
static dxe_fixture_control control;
static efi_security_file_authentication original;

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

static bool equal(const void*left,const void*right,size_t size){
	const uint8_t*a=left,*b=right;
	for(size_t i=0;i<size;i++)if(a[i]!=b[i])return false;
	return true;
}

static bool check(bool success,const char16*message){
	if(success)return true;
	table->con_stdout->output_string(table->con_stdout,L"EFI DXE probe failed: ");
	table->con_stdout->output_string(table->con_stdout,(char16*)message);
	table->con_stdout->output_string(table->con_stdout,L"\r\n");
	return false;
}

static bool secure_boot(void){
	uint8_t value=0;
	uintn_t size=sizeof(value);
	return table->runtime_services->get_var(L"SecureBoot",&global_guid,NULL,&size,&value)==EFI_SUCCESS&&
		size==sizeof(value)&&value;
}

static unsigned position(unsigned id){
	for(unsigned i=0;i<control.count;i++)if(control.entries[i]==id)return i;
	return UINT32_MAX;
}

static efi_handle driver_image(unsigned id){
	unsigned at=position(id);
	return at==UINT32_MAX?NULL:control.images[at];
}

static void restore(efi_security_arch_protocol*security,efi_event event,efi_handle image){
	security->file_authentication_state=original;
	(void)table->boot_services->close_event(event);
	(void)table->boot_services->uninstall_proto_interface(image,&control_guid,&control);
}

static efi_status efiapi authenticate(const efi_security_arch_protocol*protocol,uint32_t authentication,const efi_device_path_protocol*path){
	control.authentication_calls++;
	control.recursive_status=control.services->dispatch();
#ifdef EFI_DXE_FAULT
	__asm__ volatile("mov x9,xzr; ldr xzr,[x9]":::"x9","memory");
#endif
	if(!path)return EFI_INVALID_PARAMETER;
	const efi_device_path_protocol*node=path;
	while(node->type!=DEVICE_PATH_TYPE_END){
		if(node->length<sizeof(*node))return EFI_INVALID_PARAMETER;
		if(node->type==MEDIA_DEVICE_PATH&&node->sub_type==MEDIA_PIWG_FW_FILE_DP){
			const media_fw_vol_filepath_device_path*file=(const void*)node;
			if(file->fv_file_name.data4[7]==DXE_DENIED){
				control.denied_calls++;
				return EFI_SECURITY_VIOLATION;
			}
		}
		node=(const void*)((const uint8_t*)node+node->length);
	}
	return original(protocol,authentication,path);
}

static void efiapi notification(efi_event event,void*context){
	(void)event;
	dxe_fixture_control*state=context;
	state->notifications++;
}

static bool te_source(efi_handle image,efi_handle volume){
	const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
	const efi_device_path_protocol*source=NULL;
	efi_boot_services*boot=table->boot_services;
	if(boot->handle_proto(volume,&path_guid,(void**)&source)!=EFI_SUCCESS)return false;
	uint8_t path[256];
	size_t used=0;
	while(source->type!=DEVICE_PATH_TYPE_END){
		if(source->length<sizeof(*source)||used+source->length>128)return false;
		memcpy(path+used,source,source->length);
		used+=source->length;
		source=(const void*)((const uint8_t*)source+source->length);
	}
	media_fw_vol_filepath_device_path file={
		.header={MEDIA_DEVICE_PATH,MEDIA_PIWG_FW_FILE_DP,sizeof(file)},
		.fv_file_name=DXE_FILE_GUID(DXE_TE),
	};
	memcpy(path+used,&file,sizeof(file));
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	memcpy(path+used+sizeof(file),&end,sizeof(end));
	efi_handle child=NULL;
	if(!check(boot->load_image(false,image,(void*)path,NULL,0,&child)==EFI_SUCCESS&&child,
		L"FvFile LoadImage falls back from absent PE32 to actual TE section"))return false;
	if(!check(boot->start_image(child,NULL,NULL)==EFI_SUCCESS,L"FV-sourced TE driver executes actual relocated code and writable data"))return false;
	return check(boot->unload_image(child)==EFI_SUCCESS,L"unload the independently loaded TE driver");
}

static bool driver_lifecycle(unsigned executed){
	efi_handle provider=driver_image(DXE_PROVIDER);
	if(!check(provider!=NULL,L"retain the provider image handle"))return false;
	control.unload_failure=true;
	void*token=NULL;
	efi_status status=table->boot_services->unload_image(provider);
	if(!check(status==EFI_ACCESS_DENIED&&control.unloads==0&&
		table->boot_services->locate_proto(&token_guid,NULL,&token)==EFI_SUCCESS&&token,
		L"a denied driver unload retains its image and protocol"))return false;
	control.unload_failure=false;
	if(!check(table->boot_services->unload_image(provider)==EFI_SUCCESS&&control.unloads==1&&
		table->boot_services->locate_proto(&token_guid,NULL,&token)==EFI_NOT_FOUND,
		L"a successful driver unload removes its protocol handle"))return false;
	if(!check(control.services->dispatch()==EFI_NOT_FOUND&&control.count==executed,
		L"an unloaded driver is not redispatched"))return false;
	return true;
}

static bool gcd(efi_handle owner){
	efi_dxe_services*services=control.services;
	efi_boot_services*boot=table->boot_services;
	if(!check(services->add_io_space(efi_gcd_io_io,0x8000,0x100)==EFI_SUCCESS,L"add actual bounded GCD IO space"))return false;
	if(!check(services->add_io_space(efi_gcd_io_io,0x8080,0x100)==EFI_ACCESS_DENIED,L"overlap is transactional"))return false;
	uint64_t address=0x8040;
	if(!check(services->alloc_io_space(efi_gcd_alloc_addr,efi_gcd_io_io,4,0x20,&address,owner,NULL)==EFI_SUCCESS&&address==0x8040,
		L"aligned exact-address GCD allocation"))return false;
	efi_gcd_io_space_desc io;
	if(!check(services->get_io_space_desc(0x8048,&io)==EFI_SUCCESS&&io.base==address&&io.len==0x20&&io.image==owner,
		L"real image owner and split descriptor"))return false;
	if(!check(services->remove_io_space(address,0x20)==EFI_ACCESS_DENIED&&services->free_io_space(address,0x20)==EFI_SUCCESS&&
		services->free_io_space(address,0x20)==EFI_NOT_FOUND,L"allocated ranges cannot be removed or freed twice"))return false;
	uintn_t count=0;
	efi_gcd_io_space_desc*map=NULL;
	if(!check(services->get_io_space_map(&count,&map)==EFI_SUCCESS&&count==3&&map&&map[1].base==0x8000&&map[1].len==0x100,
		L"IO map is coalesced and returned in a real Pool"))return false;
	if(!check(boot->free_pool(map)==EFI_SUCCESS,L"free GCD map through FreePool"))return false;
	address=0;
	if(!check(services->alloc_io_space(efi_gcd_alloc_any_search_top_down,efi_gcd_io_io,5,0x20,&address,owner,NULL)==EFI_SUCCESS&&address==0x80e0,
		L"top-down aligned allocation"))return false;
	if(!check(services->free_io_space(address,0x20)==EFI_SUCCESS&&services->remove_io_space(0x8000,0x100)==EFI_SUCCESS,
		L"release and remove GCD space"))return false;
	efi_gcd_mem_space_desc*memory=NULL;
	if(!check(services->get_mem_space_map(&count,&memory)==EFI_SUCCESS&&count>1&&memory,L"GCD seeds the real physical memory inventory"))return false;
	bool firmware=false;
	for(uintn_t i=0;i<count;i++)if(memory[i].image){
		firmware=services->free_mem_space(memory[i].base,memory[i].len)==EFI_ACCESS_DENIED;
		break;
	}
	(void)boot->free_pool(memory);
	return check(firmware,L"host-managed physical resources cannot be freed by GCD clients");
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	table=system;
	efi_boot_services*boot=system->boot_services;
	for(uintn_t i=0;i<table->entries;i++)if(equal(&table->cfg_table[i].guid,&dxe_guid,sizeof(dxe_guid)))
		control.services=table->cfg_table[i].table;
	if(!check(control.services&&control.services->header.sign==EFI_DXE_SERVICES_SIGNATURE&&
		control.services->header.revision==EFI_DXE_SERVICES_REVISION,L"standard writable DXE Services configuration table"))return EFI_NOT_FOUND;
	efi_dxe_services copy=*control.services;
	uint32_t expected=copy.header.crc32,crc=0;
	copy.header.crc32=0;
	if(!check(boot->calculate_crc32(&copy,sizeof(copy),&crc)==EFI_SUCCESS&&crc==expected,L"correct PI table length, revision and CRC"))return EFI_CRC_ERROR;
	control.parent=image;
	if(!gcd(image))return EFI_DEVICE_ERROR;
	if(!check(boot->install_proto_interface(&image,&control_guid,efi_native_interface,&control)==EFI_SUCCESS,L"publish caller control protocol"))
		return EFI_PROTOCOL_ERROR;
	efi_security_arch_protocol*security=NULL;
	if(!check(boot->locate_proto(&security_guid,NULL,(void**)&security)==EFI_SUCCESS&&security,L"real Security architectural protocol"))return EFI_NOT_FOUND;
	original=security->file_authentication_state;
	security->file_authentication_state=authenticate;
	efi_event event=NULL;
	if(!check(boot->create_event_ex(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,notification,&control,&dispatch_guid,&event)==EFI_SUCCESS,
		L"register actual PI dispatch notification"))return EFI_DEVICE_ERROR;
	efi_handle volume=NULL,invalid=NULL;
	uintn_t length=_binary_dxe_root_fv_end-_binary_dxe_root_fv_start;
	if(!check(control.services->proc_fv(NULL,0,&invalid)==EFI_INVALID_PARAMETER&&
		control.services->proc_fv(_binary_dxe_root_fv_start,length,NULL)==EFI_INVALID_PARAMETER,
		L"ProcessFirmwareVolume validates its input and handle output"))return EFI_INVALID_PARAMETER;
	void*source=NULL;
	if(!check(boot->alloc_pool(efi_bs_data,length,&source)==EFI_SUCCESS&&source,L"allocate a mutable ProcessFirmwareVolume source"))
		return EFI_OUT_OF_RESOURCES;
	memcpy(source,_binary_dxe_root_fv_start,length);
	efi_status status=control.services->proc_fv(source,length,&volume);
	memset(source,0,length);
	(void)boot->free_pool(source);
	if(!check(status==EFI_SUCCESS&&volume,L"ProcessFirmwareVolume publishes an independent immutable snapshot"))
		return EFI_VOLUME_CORRUPTED;
	if(secure_boot()){
		status=control.services->dispatch();
		bool refused=check(status==EFI_NOT_FOUND&&!control.count&&!control.authentication_calls,
			L"Secure Boot refuses to dispatch unsigned firmware volume drivers");
		restore(security,event,image);
		if(!refused)return EFI_SECURITY_VIOLATION;
		return table->con_stdout->output_string(table->con_stdout,L"EFI DXE Secure Boot dispatch refusal passed\r\n");
	}
	status=control.services->dispatch();
	if(status!=EFI_SUCCESS){
		char16 text[]=L"DXE status: 0x0000000000000000\r\n";
		const char16 digits[]=L"0123456789abcdef";
		for(unsigned i=0;i<16;i++)text[29-i]=digits[(status>>(4*i))&15];
		table->con_stdout->output_string(table->con_stdout,text);
	}
	if(!check(status==EFI_SUCCESS,L"dispatch actual driver entry points"))return EFI_DEVICE_ERROR;
	if(!check(control.validation_status==EFI_SUCCESS&&control.recursive_status==EFI_ALREADY_STARTED,L"real image ownership and recursive dispatch protection"))
		return EFI_COMPROMISED_DATA;
	if(!check(position(DXE_APRIORI)==0&&position(DXE_BEFORE)<position(DXE_PROVIDER)&&position(DXE_PROVIDER)<position(DXE_AFTER)&&
		position(DXE_PROVIDER)<position(DXE_CONSUMER)&&position(DXE_CHILD)!=UINT32_MAX&&position(DXE_TE)!=UINT32_MAX,
		L"apriori, BEFORE/AFTER, protocol dependency, nested FV and TE dispatch"))
		return EFI_COMPROMISED_DATA;
	if(!check(position(DXE_SOR)==UINT32_MAX&&position(DXE_BARRIER)==UINT32_MAX&&position(DXE_DENIED)==UINT32_MAX&&
		position(DXE_FAILURE)!=UINT32_MAX&&control.denied_calls==1&&control.notifications,L"SOR, architectural barrier, security denial and PI event"))
		return EFI_COMPROMISED_DATA;
	unsigned count=control.count;
	if(!check(
		control.services->dispatch()==EFI_NOT_FOUND&&control.count==count&&control.denied_calls==1,
		L"resident, failed and untrusted images are not restarted"
	))return EFI_DEVICE_ERROR;
	const efi_guid sor=DXE_FILE_GUID(DXE_SOR),denied=DXE_FILE_GUID(DXE_DENIED);
	if(!check(control.services->schedule(volume,&sor)==EFI_SUCCESS&&control.services->schedule(volume,&sor)==EFI_NOT_FOUND&&
		control.services->trust(volume,&denied)==EFI_SUCCESS,L"Schedule requests once and Trust reuses the loaded image"))return EFI_DEVICE_ERROR;
	if(!check(control.services->dispatch()==EFI_SUCCESS&&position(DXE_SOR)!=UINT32_MAX&&position(DXE_DENIED)!=UINT32_MAX&&
		control.denied_calls==1&&control.count==count+2,L"scheduled and trusted drivers execute exactly once without reauthentication"))return EFI_DEVICE_ERROR;
	if(!check(control.services->dispatch()==EFI_NOT_FOUND,L"stable dispatch finishes with EFI_NOT_FOUND"))return EFI_DEVICE_ERROR;
	if(!driver_lifecycle(control.count))return EFI_DEVICE_ERROR;
	if(!te_source(image,volume))return EFI_LOAD_ERROR;
	restore(security,event,image);
	return table->con_stdout->output_string(table->con_stdout,L"EFI DXE Services, GCD and real dependency dispatch passed\r\n");
}
