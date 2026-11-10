/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/efi_ifr.h>
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_config_routing.h>
#include<efi/protocols/hii_package_list.h>
#include<efi/protocols/form_browser2.h>

#define SETTINGS_HEADER L"GUID=443322116655887799aabbccddeeff00&NAME=00530065007400740069006e00670073&PATH=0101060000077fff0400"
#define OTHER_HEADER L"GUID=443322116655887799aabbccddeeff00&NAME=004f0074006800650072&PATH=0101060000077fff0400"
#define SECOND_HEADER L"GUID=443322116655887799aabbccddeeff00&NAME=005300650063006f006e0064&PATH=0101060000077fff0400"

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_runtime_services*runtime;
static efi_hii_database_protocol*database;
static efi_hii_config_routing_protocol*routing;
static const efi_guid variable_guid={0x11223344,0x5566,0x7788,{0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0}};
static const uint32_t attributes=EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;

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
	size_t units=0;
	while(text[units])units++;
	return units;
}

static bool equal(const char16*left,const char16*right){
	for(size_t i=0;;i++){
		if(left[i]!=right[i])return false;
		if(!left[i])return true;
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
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"EFI IFR variable failure line ");
	(void)system_table->con_stdout->output_string(system_table->con_stdout,number+at+1);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"\r\n");
	return EFI_ABORTED;
}

#define REQUIRE(_condition) do{if(!(_condition))return failure(__LINE__);}while(0)

static void append(uint8_t*bytes,size_t*at,const void*source,size_t size){
	memcpy(bytes+*at,source,size);
	*at+=size;
}

static void efi_store(uint8_t*bytes,size_t*at,efi_varstore_id id,uint16_t size,const char*name,size_t count){
	efi_ifr_varstore_efi store={
		.header={EFI_IFR_VARSTORE_EFI_OP,sizeof(store)+count,0},
		.id=id,
		.guid=variable_guid,
		.attributes=EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,
		.size=size,
	};
	append(bytes,at,&store,sizeof(store));
	append(bytes,at,name,count);
}

static efi_status install_forms(efi_handle driver,efi_hii_handle*handle){
	uint8_t bytes[512];
	efi_hii_package_list_header list={.guid={0xabc91830,0x4501,0x4b89,{0xaa,0x21,0x32,0x1f,0x97,0x51,0x33,0x29}}};
	efi_hii_package_header package={.type=EFI_HII_PACKAGE_FORMS};
	size_t at=sizeof(list);
	append(bytes,&at,&package,sizeof(package));
	efi_ifr_form_set set={.header={EFI_IFR_FORM_SET_OP,sizeof(set)+sizeof(efi_guid),1},.guid={0},.title=1,.help=2,.flags=1};
	memcpy(set.guid,&list.guid,sizeof(set.guid));
	append(bytes,&at,&set,sizeof(set));
	static const efi_guid class_guid=EFI_HII_PLATFORM_SETUP_FORMSET_GUID;
	append(bytes,&at,&class_guid,sizeof(class_guid));
	efi_store(bytes,&at,1,6,"Settings",sizeof("Settings"));
	efi_store(bytes,&at,2,2,"Other",sizeof("Other"));
	efi_ifr_varstore_name_value names={.header={EFI_IFR_VARSTORE_NAME_VALUE_OP,sizeof(names),0},.id=3,.guid=variable_guid};
	append(bytes,&at,&names,sizeof(names));
	efi_ifr_varstore buffer={.header={EFI_IFR_VARSTORE_OP,sizeof(buffer)+sizeof("Buffer"),0},.guid={0},.id=4,.size=8};
	memcpy(buffer.guid,&variable_guid,sizeof(buffer.guid));
	append(bytes,&at,&buffer,sizeof(buffer));
	append(bytes,&at,"Buffer",sizeof("Buffer"));
	efi_ifr_form form={.header={EFI_IFR_FORM_OP,sizeof(form),1},.id=1,.title=3};
	append(bytes,&at,&form,sizeof(form));
	static const efi_ifr_op_header end={EFI_IFR_END_OP,sizeof(end),0};
	append(bytes,&at,&end,sizeof(end));
	append(bytes,&at,&end,sizeof(end));
	set.header.length=sizeof(set);
	set.flags=0;
	efi_guid form_guid;
	memcpy(&form_guid,set.guid,sizeof(form_guid));
	form_guid.data1++;
	memcpy(set.guid,&form_guid,sizeof(set.guid));
	append(bytes,&at,&set,sizeof(set));
	efi_store(bytes,&at,1,1,"Second",sizeof("Second"));
	append(bytes,&at,&form,sizeof(form));
	append(bytes,&at,&end,sizeof(end));
	append(bytes,&at,&end,sizeof(end));
	package.length=at-sizeof(list);
	uint32_t finish=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(finish);
	append(bytes,&at,&finish,sizeof(finish));
	list.length=at;
	memcpy(bytes,&list,sizeof(list));
	memcpy(bytes+sizeof(list),&package,sizeof(package));
	return database->new_package_list(database,(void*)bytes,driver,handle);
}

static efi_status verify(const uint8_t*expected,size_t count){
	uint8_t data[6];
	uintn_t size=sizeof(data);
	uint32_t actual=0;
	REQUIRE(runtime->get_var(L"Settings",&variable_guid,&actual,&size,data)==EFI_SUCCESS&&size==count&&actual==attributes);
	for(size_t i=0;i<count;i++)REQUIRE(data[i]==expected[i]);
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	system_table=system;
	boot=system->boot_services;
	runtime=system->runtime_services;
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID,route_guid=EFI_HII_CONFIG_ROUTING_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&database_guid,NULL,(void**)&database)==EFI_SUCCESS);
	REQUIRE(boot->locate_proto(&route_guid,NULL,(void**)&routing)==EFI_SUCCESS);
	uint8_t path[]={1,1,6,0,0,7,0x7f,0xff,4,0};
	static const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
	efi_handle driver=NULL;
	REQUIRE(boot->install_proto_interface(&driver,&path_guid,efi_native_interface,path)==EFI_SUCCESS);
	efi_hii_handle handle=NULL;
	REQUIRE(install_forms(driver,&handle)==EFI_SUCCESS);
	uint8_t expected[]={0,1,2,3,4,5},other[]={0xaa,0xbb},second=7;
	REQUIRE(runtime->set_var(L"Settings",&variable_guid,attributes,sizeof(expected),expected)==EFI_SUCCESS);
	REQUIRE(runtime->set_var(L"Other",&variable_guid,attributes,sizeof(other),other)==EFI_SUCCESS);
	REQUIRE(runtime->set_var(L"Second",&variable_guid,attributes,sizeof(second),&second)==EFI_SUCCESS);
	char16*request=SETTINGS_HEADER L"&OFFSET=0&WIDTH=2&OFFSET=3&WIDTH=1",*progress=NULL,*result=NULL;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_SUCCESS&&progress==request+length(request));
	REQUIRE(equal(result,SETTINGS_HEADER L"&OFFSET=0&WIDTH=2&VALUE=0100&OFFSET=3&WIDTH=1&VALUE=03"));
	REQUIRE(boot->free_pool(result)==EFI_SUCCESS);
	request=SETTINGS_HEADER;
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_SUCCESS);
	REQUIRE(equal(result,SETTINGS_HEADER L"&OFFSET=0&WIDTH=6&VALUE=050403020100")&&progress==request+length(request));
	REQUIRE(boot->free_pool(result)==EFI_SUCCESS);
	REQUIRE(routing->export_config(routing,&result)==EFI_SUCCESS);
	REQUIRE(find(result,SETTINGS_HEADER L"&OFFSET=0&WIDTH=6&VALUE=050403020100")&&find(result,OTHER_HEADER L"&OFFSET=0&WIDTH=2&VALUE=bbaa"));
	REQUIRE(find(result,SECOND_HEADER L"&OFFSET=0&WIDTH=1&VALUE=07")&&!find(result,L"ALTCFG")&&boot->free_pool(result)==EFI_SUCCESS);
	char16*configuration=SETTINGS_HEADER L"&OFFSET=1&WIDTH=2&VALUE=AA55&" OTHER_HEADER L"&OFFSET=1&WIDTH=1&VALUE=7";
	REQUIRE(routing->route_config(routing,configuration,&progress)==EFI_SUCCESS&&progress==configuration+length(configuration));
	expected[1]=0x55;
	expected[2]=0xaa;
	REQUIRE(verify(expected,sizeof(expected))==EFI_SUCCESS);
	configuration=SETTINGS_HEADER L"&OFFSET=0&WIDTH=1&VALUE=9&OFFSET=5&WIDTH=2&VALUE=1";
	REQUIRE(routing->route_config(routing,configuration,&progress)==EFI_DEVICE_ERROR&&progress==find(configuration,L"&OFFSET=5"));
	REQUIRE(verify(expected,sizeof(expected))==EFI_SUCCESS);
	configuration=SETTINGS_HEADER L"&OFFSET=0&WIDTH=1&VALUE=9&Unknown=1";
	REQUIRE(routing->route_config(routing,configuration,&progress)==EFI_INVALID_PARAMETER&&progress==find(configuration,L"&Unknown"));
	REQUIRE(verify(expected,sizeof(expected))==EFI_SUCCESS);
	request=SETTINGS_HEADER L"&Fred";
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_INVALID_PARAMETER&&progress==find(request,L"&Fred"));
	request=L"GUID=443322116655887799aabbccddeeff00&NAME=004e006f&PATH=0101060000077fff0400&OFFSET=0&WIDTH=1";
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_NOT_FOUND&&progress==request);
	REQUIRE(runtime->set_var(L"Settings",&variable_guid,attributes,5,expected)==EFI_SUCCESS);
	request=SETTINGS_HEADER L"&OFFSET=0&WIDTH=1";
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_BAD_BUFFER_SIZE);
	REQUIRE(routing->route_config(routing,SETTINGS_HEADER L"&OFFSET=0&WIDTH=1&VALUE=8",&progress)==EFI_BAD_BUFFER_SIZE);
	REQUIRE(verify(expected,5)==EFI_SUCCESS);
	REQUIRE(runtime->set_var(L"Settings",&variable_guid,attributes,7,"1234567")==EFI_SUCCESS);
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_BAD_BUFFER_SIZE);
	REQUIRE(runtime->set_var(L"Settings",&variable_guid,0,0,NULL)==EFI_SUCCESS);
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_NOT_FOUND);
	REQUIRE(routing->route_config(routing,SETTINGS_HEADER L"&OFFSET=0&WIDTH=1&VALUE=8",&progress)==EFI_NOT_FOUND);
	REQUIRE(runtime->set_var(L"Settings",&variable_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(expected),expected)==EFI_SUCCESS);
	REQUIRE(routing->extract_config(routing,request,&progress,&result)==EFI_ACCESS_DENIED);
	REQUIRE(routing->route_config(routing,SETTINGS_HEADER L"&OFFSET=0&WIDTH=1&VALUE=8",&progress)==EFI_ACCESS_DENIED);
	REQUIRE(runtime->set_var(L"Settings",&variable_guid,0,0,NULL)==EFI_SUCCESS);
	REQUIRE(runtime->set_var(L"Other",&variable_guid,0,0,NULL)==EFI_SUCCESS&&runtime->set_var(L"Second",&variable_guid,0,0,NULL)==EFI_SUCCESS);
	REQUIRE(database->remove_package_list(database,handle)==EFI_SUCCESS);
	REQUIRE(boot->uninstall_proto_interface(driver,&path_guid,path)==EFI_SUCCESS);
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI IFR variable storage probe passed\r\n");
	return EFI_SUCCESS;
}
