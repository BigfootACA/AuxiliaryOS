/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"config-access-contract.h"
#include<efi/efi_ifr.h>
#include<efi/protocols/form_browser2.h>
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_string.h>
#include<efi/protocols/loaded_image.h>

extern const uint8_t _binary_config_access_driver_efi_start[],_binary_config_access_driver_efi_end[];

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_hii_database_protocol*database;
static efi_form_browser2_protocol*browser;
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

#define REQUIRE(_condition) do{if(!(_condition))return failure(__LINE__);}while(0)

static efi_status run(efi_handle image){
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID;
	static const efi_guid browser_guid=EFI_FORM_BROWSER2_PROTOCOL_GUID;
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	static const efi_guid formset_guid=CONFIG_BROWSER_FORMSET_GUID;
	efi_loaded_image_protocol*self=NULL;
	REQUIRE(boot->handle_proto(image,&loaded_guid,(void**)&self)==EFI_SUCCESS);
	char16 mode=self->load_options_size?*(char16*)self->load_options:0;
	REQUIRE(boot->locate_proto(&database_guid,NULL,(void**)&database)==EFI_SUCCESS);
	REQUIRE(boot->locate_proto(&browser_guid,NULL,(void**)&browser)==EFI_SUCCESS);
	contract.mode=mode=='t'?CONFIG_ACCESS_BROWSER_STRING:mode?CONFIG_ACCESS_BROWSER_REQUEST:CONFIG_ACCESS_NORMAL;
	contract.browser_remove=mode=='p';
	contract.browser_concurrent=mode=='m'||mode=='k'||mode=='c';
	contract.browser_buffer=mode=='b'||mode=='j'||mode=='h'||mode=='o'||mode=='w'||mode=='g'||
		mode=='y'||mode=='z'||mode=='E'||mode=='N'||mode=='B'||mode=='F'||mode=='H'||
		mode=='L'||mode=='K';
	contract.browser_names=mode=='n'||mode=='l'||mode=='f'||mode=='i'||mode=='A'||mode=='G'||mode=='I';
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
	if(mode=='m'||mode=='k'||mode=='c'||contract.browser_route_pause||mode=='H'||mode=='L'||mode=='K'){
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
			if(mode=='i')REQUIRE(contract.routed_first_value==7&&
				contract.routed_values[0]==7&&contract.routed_values[1]==5);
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
	if(status==EFI_SUCCESS)print(L"EFI ConfigAccess browser flow passed\r\n");
	return status;
}
