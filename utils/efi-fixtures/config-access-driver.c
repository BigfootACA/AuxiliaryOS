/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"config-access-contract.h"
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/hii_package_list.h>

typedef struct fixture_path{
	efi_device_path_protocol pci;
	uint8_t function;
	uint8_t device;
	efi_device_path_protocol end;
}cdecl_attr_packed fixture_path;

static efi_boot_services*boot;
static efi_hii_config_routing_protocol*routing;
static efi_hii_database_protocol*database;
static config_access_contract*contract;
static efi_hii_config_access_protocol protocols[2];
static fixture_path paths[2]={{{1,1,6},0,1,{0x7f,0xff,4}},{{1,1,6},0,2,{0x7f,0xff,4}}};
static bool removed[2];
static uint8_t blocks[2][6]={{0,1,2,3,4,5},{0xaa,0xbb,0xcc,0xdd,0xee,0xff}};
static const efi_guid access_guid=EFI_HII_CONFIG_ACCESS_PROTOCOL_GUID,path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;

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

static size_t length(const char16*text){
	size_t count=0;
	while(text[count])count++;
	return count;
}

static const char16*find(const char16*text,const char16*needle){
	for(;*text;text++){
		size_t i=0;
		while(needle[i]&&text[i]==needle[i])i++;
		if(!needle[i])return text;
	}
	return NULL;
}

static int slot(const efi_hii_config_access_protocol*protocol){
	for(unsigned i=0;i<2;i++)if(protocol==protocols+i)return i;
	return -1;
}

static bool reentry(void){
	if(boot->unload_image(contract->driver)!=EFI_ACCESS_DENIED)contract->failed=true;
	void*pool=NULL;
	if(boot->alloc_pool(efi_bs_data,13,&pool)!=EFI_SUCCESS||boot->free_pool(pool)!=EFI_SUCCESS)contract->failed=true;
	return !contract->failed;
}

static efi_status copy(const char16*text,char16**result){
	size_t size=(length(text)+1)*sizeof(char16);
	efi_status status=boot->alloc_pool(efi_bs_data,size,(void**)result);
	if(status==EFI_SUCCESS)memcpy(*result,text,size);
	return status;
}

static efi_status efiapi extract(const efi_hii_config_access_protocol*this,const efi_string request,efi_string*progress,efi_string*result){
	int id=slot(this);
	if(id<0||!progress||!result||!reentry())return EFI_INVALID_PARAMETER;
	contract->extracts[id]++;
	*progress=request?request+length(request):NULL;
	if(contract->mode==CONFIG_ACCESS_FAULT)*(volatile uint64_t*)0=1;
	if(contract->mode==CONFIG_ACCESS_FAIL)return EFI_DEVICE_ERROR;
	if(contract->mode==CONFIG_ACCESS_BAD_RESULT){
		*result=(void*)1;
		return EFI_SUCCESS;
	}
	if(contract->mode==CONFIG_ACCESS_NON_POOL_RESULT){
		*result=CONFIG_FIXTURE_HEADER_A L"&Fred=1";
		return EFI_SUCCESS;
	}
	if(contract->mode==CONFIG_ACCESS_UNTERMINATED_RESULT){
		efi_status status=boot->alloc_pool(efi_bs_data,4096,(void**)result);
		if(status==EFI_SUCCESS)for(unsigned i=0;i<4096/sizeof(char16);i++)(*result)[i]='A';
		return status;
	}
	const char16*unknown=request?find(request,L"&Unknown"):NULL;
	if(unknown){
		*progress=(void*)unknown;
		return EFI_INVALID_PARAMETER;
	}
	const char16*header=id?CONFIG_FIXTURE_HEADER_B:CONFIG_FIXTURE_HEADER_A;
	const char16*all=id?CONFIG_FIXTURE_HEADER_B L"&OFFSET=0&WIDTH=6":CONFIG_FIXTURE_HEADER_A L"&OFFSET=0&WIDTH=6";
	const char16*names=id?CONFIG_FIXTURE_HEADER_B L"&Fred=1234":CONFIG_FIXTURE_HEADER_A L"&Fred=1234";
	efi_status status;
	if(request&&find(request,L"&Fred"))status=copy(names,result);
	else{
		char16*temporary=NULL;
		status=routing->block_to_config(routing,request?request:(char16*)all,blocks[id],sizeof(blocks[id]),&temporary,progress);
		if(!request)*progress=NULL;
		if(status!=EFI_SUCCESS)return status;
		size_t current=length(temporary),prefix=length(header);
		const char16*alternate=L"&ALTCFG=0001&OFFSET=0&WIDTH=1&VALUE=7f";
		size_t size=(current+1+prefix+length(alternate)+1)*sizeof(char16);
		status=boot->alloc_pool(efi_bs_data,size,(void**)result);
		if(status==EFI_SUCCESS){
			memcpy(*result,temporary,current*sizeof(char16));
			(*result)[current++]='&';
			memcpy(*result+current,header,prefix*sizeof(char16));
			memcpy(*result+current+prefix,alternate,(length(alternate)+1)*sizeof(char16));
		}
		if(boot->free_pool(temporary)!=EFI_SUCCESS)contract->failed=true;
	}
	if(status!=EFI_SUCCESS)return status;
	if(contract->mode==CONFIG_ACCESS_BAD_PROGRESS)*progress=(void*)1;
	if(contract->mode==CONFIG_ACCESS_WRONG_PATH){
		if(boot->free_pool(*result)!=EFI_SUCCESS)contract->failed=true;
		status=copy(id?CONFIG_FIXTURE_HEADER_A L"&Fred=1":CONFIG_FIXTURE_HEADER_B L"&Fred=1",result);
	}
	if(contract->mode==CONFIG_ACCESS_REMOVE){
		if(boot->uninstall_proto_interface(contract->handles[id],&access_guid,protocols+id)!=EFI_SUCCESS)contract->failed=true;
		else removed[id]=true;
	}
	if(contract->mode==CONFIG_ACCESS_PATH_MUTATION)paths[id].device=3;
	else paths[id].device=id+1;
	return status;
}

static efi_status efiapi route(const efi_hii_config_access_protocol*this,const efi_string configuration,efi_string*progress){
	int id=slot(this);
	if(id<0||!configuration||!progress||!reentry())return EFI_INVALID_PARAMETER;
	contract->routes[id]++;
	if(contract->mode==CONFIG_ACCESS_ROUTE_FAULT)*(volatile uint64_t*)0=1;
	const char16*unknown=find(configuration,L"&Unknown");
	if(unknown){
		*progress=(void*)unknown;
		return EFI_INVALID_PARAMETER;
	}
	uintn_t size=sizeof(blocks[id]);
	return routing->config_to_block(routing,configuration,blocks[id],&size,progress);
}

static efi_status efiapi callback(
	const efi_hii_config_access_protocol*this,efi_browser_action action,efi_question_id question,uint8_t type,
	efi_ifr_type_value*value,efi_browser_action_request*request
){
	(void)this;
	(void)action;
	(void)question;
	(void)type;
	(void)value;
	(void)request;
	return EFI_UNSUPPORTED;
}

static efi_status efiapi unload(efi_handle image){
	if(image!=contract->driver)return EFI_INVALID_PARAMETER;
	for(unsigned i=0;i<2;i++){
		if(!removed[i]&&boot->uninstall_proto_interface(contract->handles[i],&access_guid,protocols+i)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
		if(boot->uninstall_proto_interface(contract->handles[i],&path_guid,paths+i)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
		if(database->remove_package_list(database,contract->lists[i])!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	}
	contract->unloads++;
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	boot=system->boot_services;
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID,route_guid=EFI_HII_CONFIG_ROUTING_PROTOCOL_GUID;
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||loaded->load_options_size!=sizeof(*contract))return EFI_LOAD_ERROR;
	contract=loaded->load_options;
	contract->driver=image;
	loaded->unload=unload;
	if(boot->locate_proto(&route_guid,NULL,(void**)&routing)!=EFI_SUCCESS||boot->locate_proto(&database_guid,NULL,(void**)&database)!=EFI_SUCCESS)
		return EFI_LOAD_ERROR;
	for(unsigned i=0;i<2;i++){
		protocols[i]=(efi_hii_config_access_protocol){extract,route,callback};
		efi_status status=boot->install_proto_interface(contract->handles+i,&access_guid,efi_native_interface,protocols+i);
		if(status!=EFI_SUCCESS)return status;
		status=boot->install_proto_interface(contract->handles+i,&path_guid,efi_native_interface,paths+i);
		if(status!=EFI_SUCCESS)return status;
		struct{efi_hii_package_list_header header;uint32_t end;}cdecl_attr_packed list={
			.header={.guid={0x43219900+i,0x17dd,0x4421,{0xaa,0xbc,0x67,0x38,0x00,0x05,0x01,0x02}},.length=sizeof(list)},
			.end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(uint32_t),
		};
		status=database->new_package_list(database,&list.header,contract->handles[i],contract->lists+i);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}
