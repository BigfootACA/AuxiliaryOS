/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"hii-contract.h"
#include<kernel/task/pe-resource.h>
#include<limits.h>

extern const uint8_t _binary_hii_app_efi_start[],_binary_hii_app_efi_end[];
extern const uint8_t _binary_hii_driver_efi_start[],_binary_hii_driver_efi_end[];

static efi_boot_services*boot;
static efi_system_table*table;
static const efi_guid hii_guid=EFI_HII_PACKAGE_LIST_PROTOCOL_GUID;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;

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

static bool check(bool condition,const char16*description){
	if(condition)return true;
	table->con_stdout->output_string(table->con_stdout,L"EFI HII probe failed: ");
	table->con_stdout->output_string(table->con_stdout,(char16*)description);
	table->con_stdout->output_string(table->con_stdout,L"\r\n");
	return false;
}

static void notified(efi_event event,void*data){
	(void)event;
	efi_hii_fixture_contract*contract=data;
	efi_hii_package_list_protocol*list=NULL;
	efi_loaded_image_protocol*loaded=NULL;
	contract->notified++;
	if(boot->handle_proto(contract->image,&hii_guid,(void**)&list)!=EFI_SUCCESS||!list||list->length!=EFI_HII_FIXTURE_LIST_LENGTH||
		boot->handle_proto(contract->image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded||loaded->parent_handle==NULL)
		contract->notify_errors++;
}

static bool run_image(efi_handle parent,bool resident){
	efi_hii_fixture_contract contract={0};
	efi_event event=NULL;
	void*registration=NULL;
	if(!check(boot->create_event(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,notified,&contract,&event)==EFI_SUCCESS&&
		boot->register_proto_notify(&hii_guid,event,&registration)==EFI_SUCCESS,L"register HII publication callback"))return false;
	const uint8_t*start=resident?_binary_hii_driver_efi_start:_binary_hii_app_efi_start;
	const uint8_t*end=resident?_binary_hii_driver_efi_end:_binary_hii_app_efi_end;
	efi_status status=boot->load_image(false,parent,NULL,(void*)start,end-start,&contract.image);
	if(!check(status==EFI_SUCCESS&&contract.image,L"load resource image before entry"))return false;
	efi_hii_package_list_protocol*list=NULL;
	if(!check(boot->handle_proto(contract.image,&hii_guid,(void**)&list)==EFI_SUCCESS&&list&&list->length==EFI_HII_FIXTURE_LIST_LENGTH,
		L"HII protocol contains actual image data before StartImage"))return false;
	contract.resource=list;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(contract.image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded)return false;
	loaded->load_options=&contract;
	loaded->load_options_size=sizeof(contract);
	if(!check(contract.notified==1&&!contract.notify_errors,L"notification observes complete LoadedImage and HII protocol transaction"))return false;
	if(!check(boot->start_image(contract.image,NULL,NULL)==EFI_SUCCESS&&contract.entries==1,L"resource image entry verifies its mapped payload"))return false;
	if(resident){
		if(!check(boot->handle_proto(contract.image,&hii_guid,(void**)&list)==EFI_SUCCESS&&list==contract.resource,
			L"resident driver retains HII after entry returns"))return false;
		if(!check(boot->unload_image(contract.image)==EFI_SUCCESS&&contract.unloads==1,L"native driver Unload drains resource ownership"))return false;
	}
	if(!check(boot->handle_proto(contract.image,&hii_guid,(void**)&list)==EFI_INVALID_PARAMETER,L"retired image handle cannot expose HII data"))return false;
	return check(boot->close_event(event)==EFI_SUCCESS,L"release resource notification registration");
}

static uint8_t*resource_data(void*bytes,uintn_t size){
	uint8_t*data=bytes;
	uint32_t offset=0;
	memcpy(&offset,data+60,sizeof(offset));
	if(offset>size-sizeof(pe_file_header))return NULL;
	pe_file_header*header=(void*)(data+offset);
	pe_opt_header_pe64*optional=(void*)((uint8_t*)(header+1)+sizeof(pe_opt_header_common));
	pe_section_header*sections=(void*)((uint8_t*)(header+1)+header->opt_hdr_size);
	uint32_t rva=optional->data_dir[PE_DIRECTORY_RESOURCE].virt_addr;
	for(unsigned i=0;i<header->sections_cnt;i++){
		if(rva<sections[i].virtual_address||rva-sections[i].virtual_address>=sections[i].raw_data_size)continue;
		return data+sections[i].raw_data_ptr+rva-sections[i].virtual_address;
	}
	return NULL;
}

static bool malformed(efi_handle parent){
	uintn_t size=_binary_hii_app_efi_end-_binary_hii_app_efi_start;
	void*copy=NULL;
	if(boot->alloc_pool(efi_bs_data,size,&copy)!=EFI_SUCCESS)return false;
	memcpy(copy,_binary_hii_app_efi_start,size);
	uint8_t*resource=resource_data(copy,size);
	if(!resource)return false;
	pe_resource_entry*type=(void*)(resource+sizeof(pe_resource_directory));
	uint32_t original=type->offset;
	type->offset=PE_RESOURCE_DATA_DIRECTORY;
	efi_handle output=(void*)UINTN_MAX;
	if(!check(boot->load_image(false,parent,NULL,copy,size,&output)==EFI_LOAD_ERROR&&output==(void*)UINTN_MAX,
		L"malformed resource directory cannot publish an image or partial handle"))return false;
	type->offset=original;
	pe_resource_entry*name=(void*)(resource+(original&PE_RESOURCE_OFFSET_MASK)+sizeof(pe_resource_directory));
	pe_resource_entry*language=(void*)(resource+(name->offset&PE_RESOURCE_OFFSET_MASK)+sizeof(pe_resource_directory));
	pe_resource_data*descriptor=(void*)(resource+language->offset);
	/* GenFw rebases the data leaf to an image RVA; find its corresponding file bytes. */
	uint32_t pe_offset=0;
	memcpy(&pe_offset,(uint8_t*)copy+60,sizeof(pe_offset));
	pe_file_header*header=(void*)((uint8_t*)copy+pe_offset);
	pe_section_header*sections=(void*)((uint8_t*)(header+1)+header->opt_hdr_size);
	uint8_t*payload=NULL;
	for(unsigned i=0;i<header->sections_cnt;i++){
		if(descriptor->virtual_address<sections[i].virtual_address||
			descriptor->virtual_address-sections[i].virtual_address>=sections[i].raw_data_size)continue;
		payload=(uint8_t*)copy+sections[i].raw_data_ptr+descriptor->virtual_address-sections[i].virtual_address;
	}
	if(!payload)return false;
	uint32_t length=0;
	memcpy(&length,payload+sizeof(efi_guid),sizeof(length));
	uint32_t bad=UINT32_MAX;
	memcpy(payload+sizeof(efi_guid),&bad,sizeof(bad));
	if(!check(boot->load_image(false,parent,NULL,copy,size,&output)==EFI_LOAD_ERROR&&output==(void*)UINTN_MAX,
		L"HII list length cannot escape the resource payload"))return false;
	memcpy(payload+sizeof(efi_guid),&length,sizeof(length));
	uint32_t end=(EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT)|8;
	memcpy(payload+length-sizeof(end),&end,sizeof(end));
	if(!check(boot->load_image(false,parent,NULL,copy,size,&output)==EFI_LOAD_ERROR&&output==(void*)UINTN_MAX,
		L"bad END package is rejected before protocol installation"))return false;
	return boot->free_pool(copy)==EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	table=system;
	boot=system->boot_services;
	if(!run_image(image,false)||!run_image(image,true)||!malformed(image))return EFI_COMPROMISED_DATA;
	return table->con_stdout->output_string(table->con_stdout,L"EFI HII image resource probe passed\r\n");
}
