/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"config-access-contract.h"
#include<efi/efi_ifr.h>
#include<efi/protocols/form_browser2.h>
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_config_keyword.h>
#include<efi/protocols/hii_popup.h>
#include<efi/protocols/hii_string.h>
#include<efi/protocols/loaded_image.h>

extern const uint8_t _binary_config_access_driver_efi_start[],_binary_config_access_driver_efi_end[];

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_hii_database_protocol*database;
static efi_form_browser2_protocol*browser;
static efi_config_keyword_handler_protocol*keyword;
static efi_hii_popup_protocol*popup;
static config_access_contract contract;
static const efi_guid browser_formset_guid=CONFIG_BROWSER_FORMSET_GUID;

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

static void print(const char16*text){
	(void)system_table->con_stdout->output_string(system_table->con_stdout,(char16*)text);
}

static void number(unsigned value){
	char16 buffer[16];
	unsigned at=15;
	buffer[at]=0;
	do{
		buffer[--at]='0'+value%10;
		value/=10;
	}while(value);
	print(buffer+at);
}

static efi_status failure(unsigned line){
	print(L"EFI ConfigAccess failure line ");
	number(line);
	print(L"\r\n");
	return EFI_ABORTED;
}

static bool contains(const char16*text,const char16*needle){
	for(;*text;text++){
		size_t index=0;
		while(needle[index]&&text[index]==needle[index])index++;
		if(!needle[index])return true;
	}
	return false;
}

static bool equal(const char16*left,const char16*right){
	while(*left&&*left==*right)left++,right++;
	return *left==*right;
}

static const char16*find(const char16*text,const char16*needle){
	for(;*text;text++){
		size_t i=0;
		while(needle[i]&&text[i]==needle[i])i++;
		if(!needle[i])return text;
	}
	return NULL;
}

static size_t length(const char16*text){
	size_t count=0;
	while(text[count])count++;
	return count;
}
#define REQUIRE(_condition) do{if(!(_condition))return failure(__LINE__);}while(0)

static bool optional_events(const char16*name,efi_event*events,size_t count){
	uintn_t size=count*sizeof(*events);
	return system_table->runtime_services->get_var(
		name,&browser_formset_guid,NULL,&size,events
	)==EFI_SUCCESS&&size==count*sizeof(*events);
}

static void wait_gate(void){
	efi_event gate[3]={0};
	uintn_t size=sizeof(gate);
	efi_status status=system_table->runtime_services->get_var(
		L"ConfigGate",&browser_formset_guid,NULL,&size,gate);
	if(status!=EFI_SUCCESS)return;
	uintn_t index=0;
	if(size==sizeof(gate))(void)boot->wait_for_event(1,&gate[2],&index);
	else if(size!=sizeof(efi_event)*2)return;
	(void)boot->signal_event(gate[0]);
	(void)boot->wait_for_event(1,&gate[1],&index);
}

static void signal_done(void){
	efi_event done=0;
	if(optional_events(L"ConfigDone",&done,1))(void)boot->signal_event(done);
}

static efi_status wait_console_key(efi_system_table*system,char16 expected){
	if(!system||!system->con_stdin||!system->boot_services)return EFI_DEVICE_ERROR;
	for(unsigned i=0;i<5000;i++){
		uintn_t index=0;
		efi_status status=system->boot_services->wait_for_event(
			1,&system->con_stdin->wait_for_key,&index
		);
		if(status!=EFI_SUCCESS)return status;
		efi_input_key key={0};
		status=system->con_stdin->read_key_stroke(system->con_stdin,&key);
		if(status==EFI_SUCCESS)return key.unicode_char==expected?EFI_SUCCESS:EFI_DEVICE_ERROR;
		if(status!=EFI_NOT_READY)return status;
		system->boot_services->stall(1000);
	}
	return EFI_TIMEOUT;
}

static efi_status keyword_flow(efi_hii_handle handle){
	(void)handle;
	char16*progress=NULL;
	uint32_t error=0;
	char16*results=NULL;
	char16 query[16];
	memcpy(query,L"KEYWORD=One",sizeof(L"KEYWORD=One"));
	query[length(query)+1]=0x5a5a;
	static const char16 namespace[]=L"NAMESPACE=x-UEFI-Test";
	static const char16 set_one[]=L"NAMESPACE=x-UEFI-Test&KEYWORD=One&VALUE=07";
	char16 unchanged[sizeof(set_one)/sizeof(*set_one)];
	memcpy(unchanged,set_one,sizeof(set_one));
	efi_status status=keyword->set_data(keyword,set_one,&progress,&error);
	REQUIRE(status==EFI_SUCCESS&&progress==set_one+length(set_one)&&error==KEYWORD_HANDLER_NO_ERROR);
	REQUIRE(equal(unchanged,set_one));
	status=keyword->get_data(keyword,namespace,query,&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&progress==query+length(query)&&
		error==KEYWORD_HANDLER_NO_ERROR&&results&&query[length(query)+1]==0x5a5a);
	REQUIRE(contains(results,namespace)&&contains(results,L"&KEYWORD=One&VALUE=07"));
	const char16*path=find(results,L"&PATH=");
	const char16*path_end=path?find(path,L"&KEYWORD="):NULL;
	REQUIRE(path&&path_end&&path_end>path+6&&path_end-path<256);
	char16 path_value[512];
	static const char16 path_prefix[]=L"NAMESPACE=x-UEFI-Test&PATH=";
	size_t path_at=length(path_prefix);
	memcpy(path_value,path_prefix,(path_at+1)*sizeof(char16));
	path_at+=path_end-(path+6);
	memcpy(path_value+length(path_prefix),path+6,(path_end-(path+6))*sizeof(char16));
	static const char16 path_suffix[]=L"&KEYWORD=One&VALUE=05";
	memcpy(path_value+path_at,path_suffix,sizeof(path_suffix));
	status=keyword->set_data(keyword,path_value,&progress,&error);
	REQUIRE(status==EFI_SUCCESS&&error==KEYWORD_HANDLER_NO_ERROR);
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	status=keyword->get_data(keyword,namespace,L"KEYWORD=One",&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&error==KEYWORD_HANDLER_NO_ERROR&&
		contains(results,L"&KEYWORD=One&VALUE=05"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	static const char16 filtered_elements[]=L"KEYWORD=Two&ReadOnly&KEYWORD=Three";
	status=keyword->get_data(keyword,namespace,filtered_elements,&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&progress==filtered_elements+length(filtered_elements)&&
		error==KEYWORD_HANDLER_NO_ERROR&&results&&
		contains(results,L"&KEYWORD=Two&")&&contains(results,L"&KEYWORD=Three&"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	char16 filtered_path[512];
	static const char16 filtered_prefix[]=L"KEYWORD=One&";
	size_t filtered_at=length(filtered_prefix);
	memcpy(filtered_path,filtered_prefix,(filtered_at+1)*sizeof(char16));
	filtered_at+=path_end-(path+1);
	memcpy(filtered_path+length(filtered_prefix),path+1,(path_end-(path+1))*sizeof(char16));
	static const char16 filtered_suffix[]=L"&KEYWORD=Three";
	memcpy(filtered_path+filtered_at,filtered_suffix,sizeof(filtered_suffix));
	status=keyword->get_data(keyword,namespace,filtered_path,&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&error==KEYWORD_HANDLER_NO_ERROR&&results&&
		contains(results,L"&KEYWORD=One&")&&contains(results,L"&KEYWORD=Three&"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	static const char16 partial_elements[]=L"KEYWORD=One&KEYWORD=Missing&KEYWORD=Three";
	const char16*partial_progress=partial_elements+length(L"KEYWORD=One");
	status=keyword->get_data(keyword,namespace,partial_elements,&progress,&error,&results);
	REQUIRE(status==EFI_NOT_FOUND&&progress==partial_progress&&
		error==KEYWORD_HANDLER_KEYWORD_NOT_FOUND&&results&&
		contains(results,L"&KEYWORD=One&VALUE=05")&&!contains(results,L"&KEYWORD=Missing&")&&
		!contains(results,L"&KEYWORD=Three&"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);

	static const char16 truncated_namespace[]=L"NAMESPACE=x-UEFI-T&KEYWORD=One&VALUE=01";
	status=keyword->set_data(keyword,truncated_namespace,&progress,&error);
	REQUIRE(status==EFI_NOT_FOUND&&progress==truncated_namespace&&
		error==KEYWORD_HANDLER_NAMESPACE_ID_NOT_FOUND);
	status=keyword->get_data(keyword,L"NAMESPACE=x-UEFI-T",L"KEYWORD=One",
		&progress,&error,&results);
	REQUIRE(status==EFI_NOT_FOUND&&error==KEYWORD_HANDLER_NAMESPACE_ID_NOT_FOUND);
	static const char16 missing_namespace[]=L"NAMESPACE=x-UEFI-Missing&KEYWORD=One&VALUE=01";
	status=keyword->set_data(keyword,missing_namespace,&progress,&error);
	REQUIRE(status==EFI_NOT_FOUND&&progress==missing_namespace&&
		error==KEYWORD_HANDLER_NAMESPACE_ID_NOT_FOUND);
	static const char16 missing_keyword[]=L"NAMESPACE=x-UEFI-Test&KEYWORD=Missing&VALUE=01";
	status=keyword->set_data(keyword,missing_keyword,&progress,&error);
	REQUIRE(status==EFI_NOT_FOUND&&progress==missing_keyword&&error==KEYWORD_HANDLER_KEYWORD_NOT_FOUND);
	static const char16 missing_value[]=L"NAMESPACE=x-UEFI-Test&KEYWORD=One";
	status=keyword->set_data(keyword,missing_value,&progress,&error);
	REQUIRE(status==EFI_INVALID_PARAMETER&&progress==missing_value&&
		error==KEYWORD_HANDLER_MALFORMED_STRING);
	static const char16 bad_value[]=L"NAMESPACE=x-UEFI-Test&KEYWORD=One&VALUE=zz";
	status=keyword->set_data(keyword,bad_value,&progress,&error);
	REQUIRE(status==EFI_INVALID_PARAMETER&&progress==bad_value&&
		error==KEYWORD_HANDLER_MALFORMED_STRING);
	static const char16 bad_path[]=L"NAMESPACE=x-UEFI-Test&PATH=0&KEYWORD=One&VALUE=01";
	status=keyword->set_data(keyword,bad_path,&progress,&error);
	REQUIRE(status==EFI_INVALID_PARAMETER&&progress==bad_path&&
		error==KEYWORD_HANDLER_MALFORMED_STRING);
	static const char16 readonly[]=L"NAMESPACE=x-UEFI-Test&KEYWORD=Two&VALUE=01";
	status=keyword->set_data(keyword,readonly,&progress,&error);
	REQUIRE(status==EFI_ACCESS_DENIED&&progress==readonly&&
		error==KEYWORD_HANDLER_ACCESS_NOT_PERMITTED);
	static const char16 readonly_mismatch[]=
		L"NAMESPACE=x-UEFI-Test&KEYWORD=One&VALUE=01&READONLY";
	status=keyword->set_data(keyword,readonly_mismatch,&progress,&error);
	REQUIRE(status==EFI_INVALID_PARAMETER&&progress==readonly_mismatch&&
		error==KEYWORD_HANDLER_INCOMPATIBLE_VALUE_DETECTED);
	static const char16 two_elements[]=
		L"NAMESPACE=x-UEFI-Test&KEYWORD=One&VALUE=01&"
		L"NAMESPACE=x-UEFI-Test&KEYWORD=Missing&VALUE=02";
	const char16*separator=two_elements+length(L"NAMESPACE=x-UEFI-Test&KEYWORD=One&VALUE=01");
	status=keyword->set_data(keyword,two_elements,&progress,&error);
	REQUIRE(status==EFI_NOT_FOUND&&progress==separator&&error==KEYWORD_HANDLER_KEYWORD_NOT_FOUND);

	status=keyword->get_data(keyword,namespace,L"KEYWORD=Two&ReadOnly",&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&error==KEYWORD_HANDLER_NO_ERROR&&results&&
		contains(results,L"&KEYWORD=Two&VALUE=")&&contains(results,L"&READONLY"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	status=keyword->get_data(keyword,namespace,L"KEYWORD=One&ReadOnly",&progress,&error,&results);
	REQUIRE(status==EFI_INVALID_PARAMETER&&error==KEYWORD_HANDLER_INCOMPATIBLE_VALUE_DETECTED);
	static const char16 malformed_readonly_filter[]=L"KEYWORD=One&ReadOnlyJunk";
	const char16*malformed_readonly_token=
		malformed_readonly_filter+length(L"KEYWORD=One&");
	status=keyword->get_data(keyword,namespace,malformed_readonly_filter,&progress,&error,&results);
	REQUIRE(status==EFI_INVALID_PARAMETER&&progress==malformed_readonly_token&&
		error==KEYWORD_HANDLER_MALFORMED_STRING);
	static const char16 malformed_numeric_filter[]=L"KEYWORD=Two&Numeric:9";
	const char16*malformed_numeric_token=
		malformed_numeric_filter+length(L"KEYWORD=Two&");
	status=keyword->get_data(keyword,namespace,malformed_numeric_filter,&progress,&error,&results);
	REQUIRE(status==EFI_INVALID_PARAMETER&&progress==malformed_numeric_token&&
		error==KEYWORD_HANDLER_MALFORMED_STRING);
	progress=(char16*)1;
	error=UINT32_MAX;
	status=keyword->get_data(keyword,namespace,NULL,&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&progress==NULL&&results&&
		contains(results,L"&KEYWORD=One&")&&contains(results,L"&KEYWORD=Two&")&&
		contains(results,L"&KEYWORD=Three&"));
	REQUIRE(error==KEYWORD_HANDLER_NO_ERROR);
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	progress=(char16*)1;
	error=UINT32_MAX;
	status=keyword->get_data(keyword,NULL,NULL,&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&progress==NULL&&error==KEYWORD_HANDLER_NO_ERROR&&results&&
		contains(results,L"&KEYWORD=One&")&&contains(results,L"&KEYWORD=Two&")&&
		contains(results,L"&KEYWORD=Three&"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	status=keyword->get_data(keyword,L"NAMESPACE=x-UEFI-Missing",L"KEYWORD=One",
		&progress,&error,&results);
	REQUIRE(status==EFI_NOT_FOUND&&error==KEYWORD_HANDLER_NAMESPACE_ID_NOT_FOUND);
	print(L"EFI HII keyword flow passed\r\n");
	return EFI_SUCCESS;
}

static efi_status keyword_names_flow(efi_hii_handle handle){
	(void)handle;
	char16*progress=NULL;
	uint32_t error=0;
	char16*results=NULL;
	static const char16 namespace[]=L"NAMESPACE=x-UEFI-Test";
	static const char16 set_name[]=L"NAMESPACE=x-UEFI-Test&KEYWORD=One&VALUE=06";
	efi_status status=keyword->set_data(keyword,set_name,&progress,&error);
	REQUIRE(status==EFI_SUCCESS&&progress==set_name+length(set_name)&&
		error==KEYWORD_HANDLER_NO_ERROR);
	status=keyword->get_data(keyword,namespace,L"KEYWORD=One",&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&error==KEYWORD_HANDLER_NO_ERROR&&results&&
		contains(results,L"&KEYWORD=One&VALUE=06"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	static const char16 partial_names[]=L"KEYWORD=One&KEYWORD=Missing";
	const char16*partial_progress=partial_names+length(L"KEYWORD=One");
	status=keyword->get_data(keyword,namespace,partial_names,&progress,&error,&results);
	REQUIRE(status==EFI_NOT_FOUND&&progress==partial_progress&&
		error==KEYWORD_HANDLER_KEYWORD_NOT_FOUND&&results&&
		contains(results,L"&KEYWORD=One&VALUE=06"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	print(L"EFI HII keyword name-value flow passed\r\n");
	return EFI_SUCCESS;
}

static efi_status keyword_noconfig_flow(efi_hii_handle handle,efi_handle driver){
	(void)handle;
	char16*progress=NULL;
	uint32_t error=0;
	char16*results=NULL;
	static const char16 namespace[]=L"NAMESPACE=x-UEFI-Test";
	efi_status status=keyword->get_data(keyword,namespace,L"KEYWORD=One",&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&error==KEYWORD_HANDLER_NO_ERROR&&results&&
		contains(results,L"&KEYWORD=One&VALUE=00"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	static const char16 set_one[]=L"NAMESPACE=x-UEFI-Test&KEYWORD=One&VALUE=07";
	status=keyword->set_data(keyword,set_one,&progress,&error);
	REQUIRE(status==EFI_SUCCESS&&progress==set_one+length(set_one)&&error==KEYWORD_HANDLER_NO_ERROR);
	uint8_t data[3]={0};
	uintn_t size=sizeof(data);
	REQUIRE(system_table->runtime_services->get_var(L"Config",&browser_formset_guid,NULL,&size,data)==EFI_SUCCESS&&
		size==sizeof(data)&&data[0]==7&&!data[1]&&!data[2]);
	status=keyword->get_data(keyword,namespace,L"KEYWORD=One",&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&error==KEYWORD_HANDLER_NO_ERROR&&results&&
		contains(results,L"&KEYWORD=One&VALUE=07"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	REQUIRE(system_table->runtime_services->set_var(L"Config",&browser_formset_guid,
		EFI_VARIABLE_BOOTSERVICE_ACCESS,0,NULL)==EFI_SUCCESS);
	static const char16 set_missing[]=L"NAMESPACE=x-UEFI-Test&KEYWORD=One&VALUE=05";
	status=keyword->set_data(keyword,set_missing,&progress,&error);
	REQUIRE(status==EFI_DEVICE_ERROR&&error==KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR);
	uint8_t check[3]={0};
	size=sizeof(check);
	REQUIRE(system_table->runtime_services->get_var(L"Config",&browser_formset_guid,NULL,&size,check)==EFI_NOT_FOUND);
	status=keyword->get_data(keyword,namespace,L"KEYWORD=One",&progress,&error,&results);
	REQUIRE(status!=EFI_SUCCESS);
	print(L"EFI HII keyword no-config flow passed\r\n");
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	return EFI_SUCCESS;
}

static efi_status keyword_wildcard_flow(efi_hii_handle handle,efi_handle driver){
	(void)handle;
	char16*progress=NULL;
	uint32_t error=0;
	char16*results=NULL;
	static const char16 namespace[]=L"NAMESPACE=x-UEFI-Test";
	efi_status status=keyword->get_data(keyword,namespace,NULL,&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&progress==NULL&&error==KEYWORD_HANDLER_NO_ERROR&&results);
	REQUIRE(contains(results,L"&KEYWORD=One&")&&contains(results,L"&KEYWORD=Two&")&&
		contains(results,L"&KEYWORD=Three&")&&!contains(results,L"Broken"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	progress=(char16*)1;
	error=UINT32_MAX;
	status=keyword->get_data(keyword,NULL,NULL,&progress,&error,&results);
	REQUIRE(status==EFI_SUCCESS&&progress==NULL&&error==KEYWORD_HANDLER_NO_ERROR&&results&&
		contains(results,L"&KEYWORD=One&")&&contains(results,L"&KEYWORD=Two&")&&
		contains(results,L"&KEYWORD=Three&"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	print(L"EFI HII keyword wildcard flow passed\r\n");
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	return EFI_SUCCESS;
}

static efi_status keyword_frozen_flow(efi_hii_handle handle,efi_handle driver){
	(void)handle;
	efi_event events[2]={0};
	uintn_t size=sizeof(events);
	REQUIRE(system_table->runtime_services->get_var(
		L"KeywordFreezeSync",&browser_formset_guid,NULL,&size,events
	)==EFI_SUCCESS&&size==sizeof(events));
	wait_gate();
	REQUIRE(boot->signal_event(events[0])==EFI_SUCCESS);
	uintn_t index=0;
	REQUIRE(boot->wait_for_event(1,&events[1],&index)==EFI_SUCCESS&&index==0);
	static const char16 set_one[]=L"NAMESPACE=x-UEFI-Test&KEYWORD=One&VALUE=07";
	char16*progress=NULL;
	uint32_t error=0;
	efi_status status=keyword->set_data(keyword,set_one,&progress,&error);
	REQUIRE(status==EFI_ACCESS_DENIED&&progress==set_one&&
		error==KEYWORD_HANDLER_ACCESS_NOT_PERMITTED);
	uint8_t data[3]={0xaa,0xaa,0xaa};
	size=sizeof(data);
	REQUIRE(system_table->runtime_services->get_var(
		L"Config",&browser_formset_guid,NULL,&size,data
	)==EFI_SUCCESS&&size==sizeof(data)&&!data[0]&&!data[1]&&!data[2]);
	print(L"EFI HII keyword frozen flow passed\r\n");
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	return EFI_SUCCESS;
}

static efi_status handshake_hold_flow(efi_handle driver){
	efi_event events[2]={0};
	uintn_t size=sizeof(events);
	REQUIRE(system_table->runtime_services->get_var(
		L"ConfigSync",&browser_formset_guid,NULL,&size,events
	)==EFI_SUCCESS&&size==sizeof(events));
	wait_gate();
	REQUIRE(boot->signal_event(events[0])==EFI_SUCCESS);
	uintn_t index=0;
	REQUIRE(boot->wait_for_event(1,&events[1],&index)==EFI_SUCCESS&&index==0);
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	print(L"EFI HII handshake hold passed\r\n");
	return EFI_SUCCESS;
}

static efi_status keyword_unsupported_flow(efi_hii_handle handle,efi_handle driver){
	(void)handle;
	static const char16 namespace[]=L"NAMESPACE=x-UEFI-Test";
	static const char16 partial[]=L"KEYWORD=One&KEYWORD=Legacy&KEYWORD=Missing";
	const char16*legacy=partial+length(L"KEYWORD=One");
	char16*progress=NULL;
	uint32_t error=0;
	char16*results=NULL;
	efi_status status=keyword->get_data(keyword,namespace,partial,&progress,&error,&results);
	REQUIRE(status==EFI_UNSUPPORTED&&progress==legacy&&
		error==KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR&&results&&
		contains(results,L"&KEYWORD=One&VALUE=00")&&!contains(results,L"&KEYWORD=Legacy&"));
	REQUIRE(boot->free_pool(results)==EFI_SUCCESS);
	static const char16 first[]=L"KEYWORD=Legacy&KEYWORD=One";
	progress=NULL;
	error=0;
	results=NULL;
	status=keyword->get_data(keyword,namespace,first,&progress,&error,&results);
	REQUIRE(status==EFI_UNSUPPORTED&&progress==first&&
		error==KEYWORD_HANDLER_UNDEFINED_PROCESSING_ERROR&&!results);
	print(L"EFI HII keyword unsupported flow passed\r\n");
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	return EFI_SUCCESS;
}

static efi_status changing_flow(efi_hii_handle*handles,efi_handle driver){
	efi_browser_action_request request=EFI_BROWSER_ACTION_REQUEST_NONE;
	print(L"EFI HII popup changing form ready\r\n");
	efi_status status=browser->send_form(browser,handles,2,&browser_formset_guid,1,NULL,&request);
	REQUIRE(status==EFI_SUCCESS);
	REQUIRE(request==EFI_BROWSER_ACTION_REQUEST_EXIT);
	REQUIRE(contract.changing_popup_calls==1);
	REQUIRE(contract.changing_popup_status==EFI_SUCCESS);
	REQUIRE(contract.changing_popup_selection==EFI_HII_POPUP_SELECTION_YES);
	REQUIRE(contract.callback_questions[0][EFI_BROWSER_ACTION_CHANGING]==1);
	REQUIRE(contract.callback_questions[0][EFI_BROWSER_ACTION_CHANGED]==1);
	REQUIRE(!contract.callback_failed);
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	print(L"EFI HII popup changing flow passed\r\n");
	return EFI_SUCCESS;
}

static efi_status browser_overflow_flow(efi_hii_handle*handles,efi_handle driver){
	wait_gate();
	efi_browser_action_request request=EFI_BROWSER_ACTION_REQUEST_NONE;
	efi_status status=browser->send_form(
		browser,handles,2,&browser_formset_guid,1,NULL,&request
	);
	REQUIRE(status==EFI_SUCCESS);
	REQUIRE(request==EFI_BROWSER_ACTION_REQUEST_SUBMIT);
	REQUIRE(!contract.callback_failed);
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	print(L"EFI HII form browser overflow passed\r\n");
	return EFI_SUCCESS;
}

static efi_status browser_worker_retry_flow(efi_hii_handle*handles,efi_handle driver){
	REQUIRE(contract.browser_events[0]&&contract.browser_events[1]);
	wait_gate();
	REQUIRE(boot->signal_event(contract.browser_events[0])==EFI_SUCCESS);
	uintn_t index=0;
	REQUIRE(boot->wait_for_event(1,&contract.browser_events[1],&index)==EFI_SUCCESS);
	efi_browser_action_request request=EFI_BROWSER_ACTION_REQUEST_NONE;
	efi_status first=browser->send_form(
		browser,handles,2,&browser_formset_guid,1,NULL,&request
	);
	REQUIRE(first==EFI_OUT_OF_RESOURCES);
	REQUIRE(request==EFI_BROWSER_ACTION_REQUEST_NONE);
	print(L"EFI HII form browser worker retry ready\r\n");
	request=EFI_BROWSER_ACTION_REQUEST_NONE;
	efi_status second=browser->send_form(
		browser,handles,2,&browser_formset_guid,1,NULL,&request
	);
	REQUIRE(second==EFI_SUCCESS);
	REQUIRE(request==EFI_BROWSER_ACTION_REQUEST_SUBMIT);
	REQUIRE(!contract.callback_failed);
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	print(L"EFI HII form browser worker retry passed\r\n");
	return EFI_SUCCESS;
}

static efi_status popup_tpl_flow(efi_hii_handle handle,efi_handle driver){
	static const efi_tpl levels[]={TPL_NOTIFY,TPL_HIGH_LEVEL};
	for(unsigned i=0;i<ARRAY_SIZE(levels);i++){
		efi_hii_popup_selection selection=0x5a;
		efi_tpl previous=boot->raise_tpl(levels[i]);
		efi_status status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,
			EFI_HII_POPUP_TYPE_YES_NO,handle,7,&selection);
		boot->restore_tpl(previous);
		REQUIRE(status==EFI_UNSUPPORTED);
		REQUIRE(selection==0x5a);
	}
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	print(L"EFI HII popup tpl passed\r\n");
	return EFI_SUCCESS;
}

static efi_status popup_idle_flow(efi_hii_handle handle,efi_handle driver){
	(void)handle;
	efi_hii_popup_selection selection=0xff;
	wait_gate();
	print(L"EFI HII popup idle ready\r\n");
	efi_status status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,
		EFI_HII_POPUP_TYPE_OK,handle,7,&selection);
	REQUIRE(status==EFI_ABORTED&&selection==0xff);
	print(L"EFI HII popup idle passed\r\n");
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	return EFI_SUCCESS;
}

static efi_status popup_flow(efi_hii_handle handle){
	efi_hii_popup_selection selection=0xff;
	int32_t saved_col=0,saved_row=0;
	efi_status status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,4,handle,7,&selection);
	REQUIRE(status==EFI_INVALID_PARAMETER);
	status=popup->create_popup(popup,3,EFI_HII_POPUP_TYPE_OK,handle,7,NULL);
	REQUIRE(status==EFI_SUCCESS);
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,EFI_HII_POPUP_TYPE_OK,0,7,&selection);
	REQUIRE(status==EFI_INVALID_PARAMETER);
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,EFI_HII_POPUP_TYPE_OK,handle,0,&selection);
	REQUIRE(status==EFI_INVALID_PARAMETER);
	print(L"EFI HII popup OK ready\r\n");
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,EFI_HII_POPUP_TYPE_OK,
		handle,7,&selection);
	REQUIRE(status==EFI_SUCCESS&&selection==EFI_HII_POPUP_SELECTION_OK);
	print(L"EFI HII popup cancel ready\r\n");
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_WARNING,
		EFI_HII_POPUP_TYPE_OK_CANCEL,handle,7,&selection);
	REQUIRE(status==EFI_SUCCESS&&selection==EFI_HII_POPUP_SELECTION_CANCEL);
	print(L"EFI HII popup yes ready\r\n");
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_ERROR,
		EFI_HII_POPUP_TYPE_YES_NO,handle,7,&selection);
	REQUIRE(status==EFI_SUCCESS&&selection==EFI_HII_POPUP_SELECTION_YES);
	print(L"EFI HII popup yes-no-cancel ready\r\n");
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,
		EFI_HII_POPUP_TYPE_YES_NO_CANCEL,handle,7,&selection);
	REQUIRE(status==EFI_SUCCESS&&selection==EFI_HII_POPUP_SELECTION_NO);
	print(L"EFI HII popup esc ready\r\n");
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_WARNING,
		EFI_HII_POPUP_TYPE_OK_CANCEL,handle,7,&selection);
	REQUIRE(status==EFI_SUCCESS&&selection==EFI_HII_POPUP_SELECTION_CANCEL);
	print(L"EFI HII popup esc no-cancel ready\r\n");
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,
		EFI_HII_POPUP_TYPE_YES_NO,handle,7,&selection);
	REQUIRE(status==EFI_SUCCESS&&selection==EFI_HII_POPUP_SELECTION_NO);
	print(L"EFI HII popup o ready\r\n");
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,
		EFI_HII_POPUP_TYPE_OK_CANCEL,handle,7,&selection);
	REQUIRE(status==EFI_SUCCESS&&selection==EFI_HII_POPUP_SELECTION_OK);
	REQUIRE(system_table->con_stdin!=NULL);
	REQUIRE(system_table->con_stdin->reset(system_table->con_stdin,false)==EFI_SUCCESS);
	print(L"EFI HII popup stale ready\r\n");
	REQUIRE(wait_console_key(system_table,'y')==EFI_SUCCESS);
	print(L"EFI HII popup stale arrived\r\n");
	selection=0xff;
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,
		EFI_HII_POPUP_TYPE_YES_NO,handle,9,&selection);
	REQUIRE(status==EFI_SUCCESS&&selection==EFI_HII_POPUP_SELECTION_NO);
	print(L"EFI HII popup stale passed\r\n");
	REQUIRE(system_table->con_stdout&&system_table->con_stdout->mode);
	print(L"EFI HII popup nav ready\r\n");
	REQUIRE(system_table->con_stdout->set_cursor_position(
		system_table->con_stdout,5,3
	)==EFI_SUCCESS);
	saved_col=system_table->con_stdout->mode->cursor_col;
	saved_row=system_table->con_stdout->mode->cursor_row;
	selection=0xff;
	status=popup->create_popup(popup,7,
		EFI_HII_POPUP_TYPE_YES_NO_CANCEL,handle,8,&selection);
	REQUIRE(status==EFI_SUCCESS&&selection==EFI_HII_POPUP_SELECTION_NO);
	REQUIRE(system_table->con_stdout->mode->cursor_col==saved_col&&
		system_table->con_stdout->mode->cursor_row==saved_row);
	print(L"EFI HII popup nav done\r\n");
	print(L"EFI HII popup bottom ready\r\n");
	REQUIRE(system_table->con_stdout->set_cursor_position(
		system_table->con_stdout,0,24
	)==EFI_SUCCESS);
	saved_col=system_table->con_stdout->mode->cursor_col;
	saved_row=system_table->con_stdout->mode->cursor_row;
	selection=0xff;
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,
		EFI_HII_POPUP_TYPE_YES_NO_CANCEL,handle,11,&selection);
	REQUIRE(status==EFI_SUCCESS&&selection==EFI_HII_POPUP_SELECTION_NO);
	REQUIRE(system_table->con_stdout->mode->cursor_col==saved_col&&
		system_table->con_stdout->mode->cursor_row==saved_row);
	print(L"EFI HII popup bottom passed\r\n");
	selection=0xff;
	print(L"EFI HII popup null ready\r\n");
	REQUIRE(system_table->con_stdout->set_cursor_position(
		system_table->con_stdout,4,2
	)==EFI_SUCCESS);
	saved_col=system_table->con_stdout->mode->cursor_col;
	saved_row=system_table->con_stdout->mode->cursor_row;
	status=popup->create_popup(popup,EFI_HII_POPUP_STYLE_INFO,
		EFI_HII_POPUP_TYPE_OK,handle,7,NULL);
	REQUIRE(status==EFI_SUCCESS&&selection==0xff);
	REQUIRE(system_table->con_stdout->mode->cursor_col==saved_col&&
		system_table->con_stdout->mode->cursor_row==saved_row);
	print(L"EFI HII popup null passed\r\n");
	print(L"EFI HII popup flow passed\r\n");
	return EFI_SUCCESS;
}

static efi_status run(efi_handle image){
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID;
	static const efi_guid browser_guid=EFI_FORM_BROWSER2_PROTOCOL_GUID;
	static const efi_guid keyword_guid=EFI_CONFIG_KEYWORD_HANDLER_PROTOCOL_GUID;
	static const efi_guid popup_guid=EFI_HII_POPUP_PROTOCOL_GUID;
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	static const efi_guid formset_guid=CONFIG_BROWSER_FORMSET_GUID;
	efi_loaded_image_protocol*self=NULL;
	REQUIRE(boot->handle_proto(image,&loaded_guid,(void**)&self)==EFI_SUCCESS);
	char16 mode=self->load_options_size?*(char16*)self->load_options:0;
	REQUIRE(boot->locate_proto(&database_guid,NULL,(void**)&database)==EFI_SUCCESS);
	REQUIRE(boot->locate_proto(&browser_guid,NULL,(void**)&browser)==EFI_SUCCESS);
	REQUIRE(boot->locate_proto(&keyword_guid,NULL,(void**)&keyword)==EFI_SUCCESS);
	REQUIRE(boot->locate_proto(&popup_guid,NULL,(void**)&popup)==EFI_SUCCESS);
	contract.mode=mode=='M'||mode=='P'||mode=='Q'||mode=='T'||mode=='V'||mode=='W'||mode=='X'||mode=='Y'||mode=='U'?
		CONFIG_ACCESS_KEYWORD:
		mode=='C'?CONFIG_ACCESS_BROWSER_POPUP:
		mode=='t'?CONFIG_ACCESS_BROWSER_STRING:mode?CONFIG_ACCESS_BROWSER_REQUEST:CONFIG_ACCESS_NORMAL;
	contract.no_config_access=mode=='V'||mode=='X'||mode=='Y'||mode=='U';
	contract.keyword_broken=mode=='X';
	contract.keyword_unsupported=mode=='U';
	contract.browser_remove=mode=='p';
	contract.browser_concurrent=mode=='m'||mode=='k'||mode=='c';
	contract.browser_buffer=mode=='b'||mode=='j'||mode=='h'||mode=='o'||mode=='w'||mode=='g'||
		mode=='y'||mode=='z'||mode=='E'||mode=='N'||mode=='B'||mode=='F'||mode=='H'||
		mode=='L'||mode=='K';
	contract.browser_names=mode=='n'||mode=='l'||mode=='f'||mode=='i'||mode=='A'||mode=='G'||mode=='I'||mode=='Q';
	contract.browser_empty_names=mode=='I';
	contract.browser_alias=mode=='A'||mode=='B';
	contract.browser_route_pause=mode=='o'||mode=='i'||mode=='y'||mode=='z';
	contract.browser_extract_fail=mode=='w'||mode=='E';
	contract.browser_extract_pause=mode=='L';
	contract.browser_retrieve_pause=mode=='K';
	contract.browser_extract_invalid=mode=='g';
	contract.browser_route_fail=mode=='h'||mode=='f'||mode=='N';
	contract.browser_route_write_fail=mode=='H';
	contract.browser_not_ready=mode=='E'||mode=='N';
	if(mode=='m'||mode=='k'||mode=='c'||mode=='S'||contract.browser_route_pause||
		mode=='H'||mode=='L'||mode=='K'){
		uintn_t event_size=sizeof(contract.browser_events);
		REQUIRE(system_table->runtime_services->get_var(
			L"ConfigSync",&formset_guid,NULL,&event_size,contract.browser_events
		)==EFI_SUCCESS&&event_size==sizeof(contract.browser_events));
	}
	switch(mode){
		case 's':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_SUBMIT;break;
		case 'J':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_SUBMIT;break;
		case 'K':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD_EXIT;break;
		case 'x':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_EXIT;break;
		case 'u':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_FORM_SUBMIT_EXIT;break;
		case 'v':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD_EXIT;break;
		case 'a':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_FORM_APPLY;break;
		case 'd':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD;break;
		case 'q':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_QUESTION_APPLY;break;
		case 'r':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_RESET;break;
		case 'o':case 'i':case 'y':case 'z':contract.browser_request=EFI_BROWSER_ACTION_REQUEST_FORM_APPLY;break;
		default:break;
	}
	if(mode){
		uint8_t initial[24]={0};
		REQUIRE(system_table->runtime_services->set_var(
			L"Config",&formset_guid,EFI_VARIABLE_BOOTSERVICE_ACCESS,mode=='t'?sizeof(initial):3,initial
		)==EFI_SUCCESS);
	}
	size_t size=_binary_config_access_driver_efi_end-_binary_config_access_driver_efi_start;
	efi_handle driver=NULL;
	REQUIRE(boot->load_image(false,image,NULL,(void*)_binary_config_access_driver_efi_start,
		size,&driver)==EFI_SUCCESS);
	efi_loaded_image_protocol*loaded=NULL;
	REQUIRE(boot->handle_proto(driver,&loaded_guid,(void**)&loaded)==EFI_SUCCESS);
	loaded->load_options=&contract;
	loaded->load_options_size=sizeof(contract);
	efi_status start_status=boot->start_image(driver,NULL,NULL);
	if(start_status!=EFI_SUCCESS){
		print(L"EFI ConfigAccess driver status ");
		number((unsigned)start_status);
		print(L"\r\n");
	}
	REQUIRE(start_status==EFI_SUCCESS);
	uintn_t bytes=0;
	REQUIRE(database->list_package_lists(database,EFI_HII_PACKAGE_FORMS,NULL,&bytes,NULL)==EFI_BUFFER_TOO_SMALL);
	efi_hii_handle handles[2]={0};
	REQUIRE(bytes==sizeof(handles));
	REQUIRE(database->list_package_lists(database,EFI_HII_PACKAGE_FORMS,NULL,&bytes,handles)==EFI_SUCCESS);
	if(mode=='M')return keyword_flow(handles[0]);
	if(mode=='Q')return keyword_names_flow(handles[0]);
	if(mode=='V')return keyword_noconfig_flow(handles[0],driver);
	if(mode=='W')return popup_idle_flow(handles[0],driver);
	if(mode=='X')return keyword_wildcard_flow(handles[0],driver);
	if(mode=='Y')return keyword_frozen_flow(handles[0],driver);
	if(mode=='U')return keyword_unsupported_flow(handles[0],driver);
	if(mode=='C')return changing_flow(handles,driver);
	if(mode=='P')return popup_flow(handles[0]);
	if(mode=='R')return browser_overflow_flow(handles,driver);
	if(mode=='S')return browser_worker_retry_flow(handles,driver);
	if(mode=='T')return popup_tpl_flow(handles[0],driver);
	if(mode=='D')return handshake_hold_flow(driver);
	if(mode=='Z'){
		efi_browser_action_request idle_request=EFI_BROWSER_ACTION_REQUEST_NONE;
		wait_gate();
		print(L"EFI HII form browser idle ready\r\n");
		efi_status idle_status=browser->send_form(
			browser,handles,2,&browser_formset_guid,1,NULL,&idle_request
		);
		REQUIRE(idle_status==EFI_ABORTED);
		print(L"EFI HII form browser idle passed\r\n");
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	efi_browser_action_request request=EFI_BROWSER_ACTION_REQUEST_NONE;
	efi_status send_status=browser->send_form(browser,handles,2,&formset_guid,mode=='t'?3:1,NULL,&request);
	if(mode=='J'||mode=='K'){
		REQUIRE(send_status==EFI_INVALID_PARAMETER&&request==EFI_BROWSER_ACTION_REQUEST_NONE);
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(contract.browser_extract_fail||contract.browser_extract_invalid){
		REQUIRE(send_status==(contract.browser_not_ready?EFI_NOT_READY:
			contract.browser_extract_fail?EFI_DEVICE_ERROR:EFI_INVALID_PARAMETER));
		REQUIRE(contract.extracts[0]==1&&!contract.routes[0]);
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(contract.browser_route_fail||contract.browser_route_write_fail){
		static const efi_guid routing_guid=EFI_HII_CONFIG_ROUTING_PROTOCOL_GUID;
		efi_hii_config_routing_protocol*routing=NULL;
		char16*progress=NULL,*response=NULL;
		char16*config=contract.browser_buffer?
			L"GUID=127727848109ca4c9e65d51071ab1922&NAME=0043006f006e006600690067&PATH=0101060000017fff0400&OFFSET=0&WIDTH=3":
			L"GUID=127727848109ca4c9e65d51071ab1922&NAME=&PATH=0101060000017fff0400&One&Two&Three";
		REQUIRE(send_status==(contract.browser_not_ready?EFI_NOT_READY:EFI_DEVICE_ERROR)&&contract.routes[0]==1);
		REQUIRE(boot->locate_proto(&routing_guid,NULL,(void**)&routing)==EFI_SUCCESS);
		REQUIRE(routing->extract_config(routing,config,&progress,&response)==EFI_SUCCESS&&response);
		REQUIRE(contains(response,contract.browser_route_write_fail?L"&VALUE=020107":
			contract.browser_buffer?L"&VALUE=020103":L"&One=03"));
		REQUIRE(boot->free_pool(response)==EFI_SUCCESS);
		if(contract.browser_route_write_fail){
			uintn_t index=0;
			REQUIRE(boot->signal_event(contract.browser_events[0])==EFI_SUCCESS);
			REQUIRE(boot->wait_for_event(1,&contract.browser_events[1],&index)==EFI_SUCCESS);
			request=EFI_BROWSER_ACTION_REQUEST_NONE;
			REQUIRE(browser->send_form(browser,handles,2,&formset_guid,1,NULL,&request)==EFI_SUCCESS);
			REQUIRE(contract.routes[0]==2&&contract.routed_values[1]==7);
		}
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(mode=='y'){
		REQUIRE(send_status==EFI_ABORTED&&contract.routes[0]==1&&
			!contract.callbacks[EFI_BROWSER_ACTION_SUBMITTED]);
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(mode=='c'){
		REQUIRE(send_status==EFI_ABORTED&&!contract.callback_questions[0][EFI_BROWSER_ACTION_CHANGED]);
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(mode=='p'){
		REQUIRE(send_status==EFI_MEDIA_CHANGED&&!contract.callback_failed);
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(mode=='t'&&send_status!=EFI_SUCCESS){
		print(L"EFI ConfigAccess string callback failure ");
		number(contract.callback_failed);
		print(L" status ");
		number((unsigned)send_status);
		print(L"\r\n");
	}
	REQUIRE(send_status==EFI_SUCCESS);
	if(mode=='L'){
		REQUIRE(request==EFI_BROWSER_ACTION_REQUEST_SUBMIT&&contract.routes[0]==1&&
			contract.routed_first_value==5&&!contract.callback_failed);
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(mode=='F'||mode=='G'){
		REQUIRE(request==EFI_BROWSER_ACTION_REQUEST_SUBMIT&&contract.routes[0]==1&&
			contract.routed_first_value==0&&!contract.callback_failed);
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(contract.browser_alias){
		REQUIRE(request==EFI_BROWSER_ACTION_REQUEST_SUBMIT&&contract.routes[0]==1&&
			contract.routed_first_value==7&&!contract.callback_failed);
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(contract.browser_buffer||contract.browser_names){
		REQUIRE(request==((mode=='b'||mode=='n'||mode=='o'||mode=='i'||mode=='I')?
			EFI_BROWSER_ACTION_REQUEST_SUBMIT:EFI_BROWSER_ACTION_REQUEST_EXIT));
		REQUIRE(contract.extracts[0]&&!contract.callback_failed);
		REQUIRE(contract.open_first_value==3);
		if(contract.browser_route_pause){
			REQUIRE(contract.routes[0]==2&&contract.routed_values[0]==7&&contract.routed_values[1]==5);
			REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
			return EFI_SUCCESS;
		}
		REQUIRE(contract.routes[0]==((mode=='j'||mode=='l')?0:1));
		REQUIRE((mode=='b'||mode=='n'||mode=='I')?contract.routed_first_value==7:contract.close_first_value==3);
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(mode=='t'){
		REQUIRE(request==EFI_BROWSER_ACTION_REQUEST_SUBMIT&&!contract.callback_failed);
		uint8_t actual[24]={0};
		uintn_t actual_size=sizeof(actual);
		REQUIRE(system_table->runtime_services->get_var(L"Config",&formset_guid,NULL,&actual_size,actual)==EFI_SUCCESS);
		REQUIRE(actual_size==sizeof(actual));
		REQUIRE(actual[4]=='x'&&actual[6]=='y'&&actual[8]==0&&actual[14]=='z'&&actual[16]=='z'&&actual[18]==0);
		static const efi_guid string_guid=EFI_HII_STRING_PROTOCOL_GUID;
		efi_hii_string_protocol*strings=NULL;
		REQUIRE(boot->locate_proto(&string_guid,NULL,(void**)&strings)==EFI_SUCCESS);
		for(unsigned i=0;i<2;i++){
			char16 text[8]={1};
			uintn_t text_size=sizeof(text);
			REQUIRE(contract.browser_tokens[i]&&strings->get_string(
				strings,"en-US",contract.lists[0],contract.browser_tokens[i],text,&text_size,NULL
			)==EFI_SUCCESS&&text_size==sizeof(char16)&&!text[0]);
		}
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	if(mode){
		efi_browser_action_request expected=contract.browser_request;
		if(mode=='m')expected=EFI_BROWSER_ACTION_REQUEST_SUBMIT;
		if(mode=='a'||mode=='q'||mode=='e')expected=EFI_BROWSER_ACTION_REQUEST_EXIT;
		if(mode=='d')expected=EFI_BROWSER_ACTION_REQUEST_SUBMIT;
		REQUIRE(request==expected);
		uint8_t actual[3]={0};
		uintn_t actual_size=sizeof(actual);
		REQUIRE(system_table->runtime_services->get_var(L"Config",&formset_guid,NULL,&actual_size,actual)==EFI_SUCCESS);
		REQUIRE(actual_size==sizeof(actual));
		REQUIRE(actual[0]==(mode=='m'?5:(mode=='s'||mode=='u'||mode=='a'||mode=='q')?7:0));
		REQUIRE(actual[1]==0&&actual[2]==((mode=='s'||mode=='d'||mode=='m')?7:0)&&!contract.callback_failed);
		if(mode=='e')REQUIRE(contract.close_first_value==0);
		REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
		return EFI_SUCCESS;
	}
	REQUIRE(request==EFI_BROWSER_ACTION_REQUEST_SUBMIT);
	REQUIRE(contract.nested_status==EFI_SUCCESS);
	REQUIRE(contract.callbacks[EFI_BROWSER_ACTION_FORM_OPEN]==5);
	REQUIRE(contract.callbacks[EFI_BROWSER_ACTION_RETRIEVE]==5);
	REQUIRE(contract.callbacks[EFI_BROWSER_ACTION_CHANGING]==2);
	REQUIRE(contract.callbacks[EFI_BROWSER_ACTION_CHANGED]==1);
	REQUIRE(contract.callback_questions[1][EFI_BROWSER_ACTION_CHANGING]==2);
	REQUIRE(contract.callback_questions[1][EFI_BROWSER_ACTION_CHANGED]==1);
	REQUIRE(contract.callback_change_values[0]==1&&contract.callback_change_values[1]==1);
	REQUIRE(contract.callbacks[EFI_BROWSER_ACTION_SUBMITTED]==1);
	REQUIRE(contract.callbacks[EFI_BROWSER_ACTION_FORM_CLOSE]==5);
	static const uint8_t events[]={0x31,0x32,0x31,0x32,0x41,0x42,0x41,0x42,0x33,0x43};
	REQUIRE(contract.callback_event_count==sizeof(events));
	for(unsigned i=0;i<sizeof(events);i++)REQUIRE(contract.callback_events[i]==events[i]);
	REQUIRE(!contract.callback_failed);
	REQUIRE(boot->unload_image(driver)==EFI_SUCCESS&&contract.unloads==1);
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	system_table=system;
	boot=system->boot_services;
	efi_status status=run(image);
	signal_done();
	if(status==EFI_SUCCESS)print(L"EFI ConfigAccess browser flow passed\r\n");
	return status;
}
