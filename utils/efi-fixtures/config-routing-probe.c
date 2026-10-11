/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"config-access-contract.h"
#include<efi/protocols/loaded_image.h>
#include<limits.h>

extern const uint8_t _binary_config_access_driver_efi_start[],_binary_config_access_driver_efi_end[];

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_hii_config_routing_protocol*routing;
static config_access_contract contract;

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
	size_t size=0;
	while(text[size])size++;
	return size;
}

static bool equal(const char16*a,const char16*b){
	for(size_t i=0;;i++){
		if(a[i]!=b[i])return false;
		if(!a[i])return true;
	}
}

static const char16*find(const char16*text,const char16*needle){
	for(;*text;text++){
		size_t i=0;
		while(needle[i]&&text[i]==needle[i])i++;
		if(!needle[i])return text;
	}
	return NULL;
}

static efi_status failure(unsigned line){
	char16 number[16]={0};
	unsigned at=14;
	do{
		number[at--]='0'+line%10;
		line/=10;
	}while(line);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"EFI ConfigRouting failure line ");
	(void)system_table->con_stdout->output_string(system_table->con_stdout,number+at+1);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"\r\n");
	return EFI_ABORTED;
}

#define REQUIRE(_condition) do{if(!(_condition))return failure(__LINE__);}while(0)

static efi_status conversion_test(void){
	char16*request=CONFIG_FIXTURE_HEADER_A L"&OFFSET=0&WIDTH=2&OFFSET=3&WIDTH=1";
	char16*response=CONFIG_FIXTURE_HEADER_A L"&OFFSET=0&WIDTH=2&VALUE=aa55&OFFSET=3&WIDTH=1&VALUE=07";
	uint8_t block[]={0x55,0xaa,2,7,4,5};
	char16*result=NULL,*progress=NULL;
	REQUIRE(routing->block_to_config(routing,request,block,sizeof(block),&result,&progress)==EFI_SUCCESS);
	REQUIRE(equal(result,response)&&progress==request+length(request)&&boot->free_pool(result)==EFI_SUCCESS);
	result=(void*)0x1234;
	REQUIRE(routing->block_to_config(routing,request,block,1,&result,&progress)==EFI_DEVICE_ERROR&&result==(void*)0x1234);
	REQUIRE(routing->block_to_config(routing,NULL,block,sizeof(block),&result,&progress)==EFI_INVALID_PARAMETER&&!progress);
	REQUIRE(routing->block_to_config(routing,request,NULL,sizeof(block),&result,&progress)==EFI_INVALID_PARAMETER&&progress==request);
	char16*bad=CONFIG_FIXTURE_HEADER_A L"&OFFSET=0&WIDTH=2&Unknown";
	REQUIRE(routing->block_to_config(routing,bad,block,sizeof(block),&result,&progress)==EFI_INVALID_PARAMETER);
	REQUIRE(progress==find(bad,L"&Unknown")&&result==(void*)0x1234);
	uint8_t bytes[6]={9,9,9,9,9,9};
	uintn_t size=sizeof(bytes);
	REQUIRE(routing->config_to_block(routing,response,bytes,&size,&progress)==EFI_SUCCESS&&progress==response+length(response));
	REQUIRE(size==3&&bytes[0]==0x55&&bytes[1]==0xaa&&bytes[2]==9&&bytes[3]==7&&bytes[4]==9);
	memset(bytes,9,sizeof(bytes));
	size=1;
	REQUIRE(routing->config_to_block(routing,response,bytes,&size,&progress)==EFI_BUFFER_TOO_SMALL&&size==4);
	REQUIRE(bytes[0]==9&&bytes[1]==9&&bytes[3]==9);
	size=0;
	REQUIRE(routing->config_to_block(routing,response,NULL,&size,&progress)==EFI_BUFFER_TOO_SMALL&&size==4);
	char16*partial=CONFIG_FIXTURE_HEADER_A L"&OFFSET=1&WIDTH=2&VALUE=abc&Unknown=1";
	size=sizeof(bytes);
	REQUIRE(routing->config_to_block(routing,partial,bytes,&size,&progress)==EFI_INVALID_PARAMETER);
	REQUIRE(progress==find(partial,L"&Unknown")&&bytes[0]==9&&bytes[1]==0xbc&&bytes[2]==0x0a&&size==sizeof(bytes));
	char16*overlap=L"OFFSET=0&WIDTH=2&VALUE=aa55&OFFSET=1&WIDTH=1&VALUE=7";
	size=sizeof(bytes);
	REQUIRE(routing->config_to_block(routing,overlap,bytes,&size,&progress)==EFI_SUCCESS&&size==1&&bytes[0]==0x55&&bytes[1]==7);
	char16*leading=L"OFFSET=0&WIDTH=1&VALUE=000000ff";
	size=sizeof(bytes);
	REQUIRE(routing->config_to_block(routing,leading,bytes,&size,&progress)==EFI_SUCCESS&&size==0&&bytes[0]==255);
	char16*overflow=L"OFFSET=ffffffffffffffff&WIDTH=2&VALUE=1";
	size=sizeof(bytes);
	REQUIRE(routing->config_to_block(routing,overflow,bytes,&size,&progress)==EFI_INVALID_PARAMETER&&size==sizeof(bytes)&&bytes[0]==255);
	char16*wide=L"OFFSET=0&WIDTH=1&VALUE=1ff";
	REQUIRE(routing->config_to_block(routing,wide,bytes,&size,&progress)==EFI_INVALID_PARAMETER&&bytes[0]==255);
	char16*zero=L"OFFSET=0&WIDTH=0&VALUE=1";
	REQUIRE(routing->config_to_block(routing,zero,bytes,&size,&progress)==EFI_INVALID_PARAMETER);
	return EFI_SUCCESS;
}

static efi_status alt_test(void){
	char16*config=CONFIG_FIXTURE_HEADER_A L"&Fred=1234&" CONFIG_FIXTURE_HEADER_A L"&ALTCFG=0001&Fred=5678&"
		CONFIG_FIXTURE_HEADER_B L"&Fred=abcd";
	char16*result=NULL;
	efi_guid guid={0x11223344,0x5566,0x7788,{0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0}};
	uint8_t path[]={1,1,6,0,0,1,0x7f,0xff,4,0};
	uint16_t alt=1;
	REQUIRE(routing->get_alt_config(routing,config,&guid,L"Test",(void*)path,NULL,&result)==EFI_SUCCESS);
	REQUIRE(equal(result,CONFIG_FIXTURE_HEADER_A L"&Fred=1234")&&boot->free_pool(result)==EFI_SUCCESS);
	REQUIRE(routing->get_alt_config(routing,config,&guid,L"Test",(void*)path,&alt,&result)==EFI_SUCCESS);
	REQUIRE(equal(result,CONFIG_FIXTURE_HEADER_A L"&Fred=5678")&&!find(result,L"ALTCFG")&&boot->free_pool(result)==EFI_SUCCESS);
	path[5]=2;
	REQUIRE(routing->get_alt_config(routing,config,NULL,NULL,(void*)path,NULL,&result)==EFI_SUCCESS);
	REQUIRE(equal(result,CONFIG_FIXTURE_HEADER_B L"&Fred=abcd")&&boot->free_pool(result)==EFI_SUCCESS);
	result=(void*)0x1234;
	alt=2;
	REQUIRE(routing->get_alt_config(routing,config,NULL,NULL,NULL,&alt,&result)==EFI_NOT_FOUND&&result==(void*)0x1234);
	guid.data1++;
	REQUIRE(routing->get_alt_config(routing,config,&guid,NULL,NULL,NULL,&result)==EFI_NOT_FOUND&&result==(void*)0x1234);
	REQUIRE(routing->get_alt_config(routing,config,NULL,L"No",NULL,NULL,&result)==EFI_NOT_FOUND);
	REQUIRE(routing->get_alt_config(routing,L"GUID=0",NULL,NULL,NULL,NULL,&result)==EFI_INVALID_PARAMETER);
	return EFI_SUCCESS;
}

static efi_status routing_test(void){
	char16*request=CONFIG_FIXTURE_HEADER_A L"&OFFSET=0&WIDTH=2&" CONFIG_FIXTURE_HEADER_B L"&OFFSET=0&WIDTH=2";
	char16*result=NULL,*progress=NULL;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_SUCCESS&&progress==request+length(request));
	REQUIRE(find(result,L"&VALUE=0100")&&find(result,L"&VALUE=bbaa")&&find(result,L"&ALTCFG=0001"));
	REQUIRE(contract.extracts[0]==1&&contract.extracts[1]==1&&!contract.failed&&boot->free_pool(result)==EFI_SUCCESS);
	REQUIRE(routing->export_config(routing,&result)==EFI_SUCCESS&&find(result,L"&VALUE=050403020100")&&find(result,L"&VALUE=ffeeddccbbaa"));
	REQUIRE(boot->free_pool(result)==EFI_SUCCESS&&contract.extracts[0]==2&&contract.extracts[1]==2);
	char16*configuration=CONFIG_FIXTURE_HEADER_A L"&OFFSET=0&WIDTH=2&VALUE=1234&"
		CONFIG_FIXTURE_HEADER_B L"&OFFSET=1&WIDTH=1&VALUE=ab";
#ifdef EFI_CONFIG_ROUTE_FAULT
	contract.mode=CONFIG_ACCESS_ROUTE_FAULT;
#endif
	REQUIRE(routing->route_config(routing,configuration,&progress)==EFI_SUCCESS&&progress==configuration+length(configuration));
	REQUIRE(contract.routes[0]==1&&contract.routes[1]==1&&!contract.failed);
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_SUCCESS&&find(result,L"&VALUE=1234")&&find(result,L"&VALUE=abaa"));
	REQUIRE(boot->free_pool(result)==EFI_SUCCESS);
	char16*names=CONFIG_FIXTURE_HEADER_A L"&Fred";
	REQUIRE(routing->extract_config(routing,names,&progress,&result)==EFI_SUCCESS&&equal(result,CONFIG_FIXTURE_HEADER_A L"&Fred=1234"));
	REQUIRE(boot->free_pool(result)==EFI_SUCCESS);
	char16*partial=CONFIG_FIXTURE_HEADER_A L"&OFFSET=0&WIDTH=1&VALUE=7&" CONFIG_FIXTURE_HEADER_B L"&Unknown=1";
	REQUIRE(routing->route_config(routing,partial,&progress)==EFI_INVALID_PARAMETER&&progress==find(partial,L"&Unknown"));
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_SUCCESS&&find(result,L"&VALUE=1207"));
	REQUIRE(boot->free_pool(result)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

static efi_status error_test(void){
	char16*request=CONFIG_FIXTURE_HEADER_A L"&OFFSET=0&WIDTH=1";
	char16*unknown=CONFIG_FIXTURE_HEADER_A L"&Unknown";
	char16*absent=CONFIG_FIXTURE_GUID_TEXT L"0101060000037fff0400&Fred";
	char16*result=(void*)0x1234,*progress=NULL;
	REQUIRE(routing->extract_config(routing,absent,&progress,&result)==EFI_NOT_FOUND&&progress==absent&&result==(void*)0x1234);
	REQUIRE(routing->extract_config(routing,NULL,&progress,&result)==EFI_INVALID_PARAMETER&&!progress);
	REQUIRE(routing->extract_config(routing,unknown,&progress,&result)==EFI_INVALID_PARAMETER&&progress==find(unknown,L"&Unknown"));
	contract.mode=CONFIG_ACCESS_FAIL;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_DEVICE_ERROR&&result==(void*)0x1234);
	contract.mode=CONFIG_ACCESS_BAD_RESULT;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_INVALID_PARAMETER&&result==(void*)0x1234);
	contract.mode=CONFIG_ACCESS_NON_POOL_RESULT;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_INVALID_PARAMETER&&result==(void*)0x1234);
	contract.mode=CONFIG_ACCESS_UNTERMINATED_RESULT;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_INVALID_PARAMETER&&result==(void*)0x1234);
	contract.mode=CONFIG_ACCESS_BAD_PROGRESS;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_INVALID_PARAMETER&&progress==request&&result==(void*)0x1234);
	contract.mode=CONFIG_ACCESS_WRONG_PATH;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_INVALID_PARAMETER&&result==(void*)0x1234);
	contract.mode=CONFIG_ACCESS_PATH_MUTATION;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_MEDIA_CHANGED&&result==(void*)0x1234);
	contract.mode=CONFIG_ACCESS_NORMAL;
	/* A later call finds the mutated public path, and the driver restoring it is itself detected. */
	char16*mutated=CONFIG_FIXTURE_GUID_TEXT L"0101060000037fff0400&OFFSET=0&WIDTH=1";
	REQUIRE(routing->extract_config(routing,mutated,&progress,&result)==EFI_MEDIA_CHANGED&&result==(void*)0x1234);
	contract.mode=CONFIG_ACCESS_REMOVE;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_MEDIA_CHANGED&&result==(void*)0x1234);
	contract.mode=CONFIG_ACCESS_NORMAL;
	REQUIRE(boot->unload_image(contract.driver)==EFI_SUCCESS&&contract.unloads==1&&!contract.failed);
	REQUIRE(routing->export_config(routing,&result)==EFI_NOT_FOUND&&result==(void*)0x1234);
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	system_table=system;
	boot=system->boot_services;
	static const efi_guid route_guid=EFI_HII_CONFIG_ROUTING_PROTOCOL_GUID,loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&route_guid,NULL,(void**)&routing)==EFI_SUCCESS);
	REQUIRE(conversion_test()==EFI_SUCCESS&&alt_test()==EFI_SUCCESS);
	char16*result=NULL;
	REQUIRE(routing->export_config(routing,&result)==EFI_NOT_FOUND&&!result);
	size_t size=_binary_config_access_driver_efi_end-_binary_config_access_driver_efi_start;
	efi_handle driver=NULL;
	REQUIRE(boot->load_image(false,image,NULL,(void*)_binary_config_access_driver_efi_start,size,&driver)==EFI_SUCCESS);
	efi_loaded_image_protocol*loaded=NULL;
	REQUIRE(boot->handle_proto(driver,&loaded_guid,(void**)&loaded)==EFI_SUCCESS);
	loaded->load_options=&contract;
	loaded->load_options_size=sizeof(contract);
	REQUIRE(boot->start_image(driver,NULL,NULL)==EFI_SUCCESS&&contract.driver==driver);
#ifdef EFI_CONFIG_ACCESS_FAULT
	contract.mode=CONFIG_ACCESS_FAULT;
#endif
	REQUIRE(routing_test()==EFI_SUCCESS&&error_test()==EFI_SUCCESS);
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI ConfigRouting and access probe passed\r\n");
	return EFI_SUCCESS;
}
