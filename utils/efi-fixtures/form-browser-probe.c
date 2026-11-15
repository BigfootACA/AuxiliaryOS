/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/efi_ifr.h>
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_config_routing.h>
#include<efi/protocols/hii_package_list.h>
#include<efi/protocols/form_browser2.h>

#define TARGET_GUID EFI_HII_PLATFORM_SETUP_FORMSET_GUID
#define OTHER_GUID {0x53f4b1d0,0x37ca,0x4ef5,{0x91,0x8a,0x14,0xb5,0x00,0xe9,0x5d,0x71}}
#define STORE_GUID {0x8c4a0e21,0x7b3c,0x4c18,{0x80,0x32,0x3f,0xa1,0x60,0x71,0x22,0x19}}
#define TARGET_HANDLE_MARKER 0x46425232U

typedef struct probe{
	efi_system_table*system;
	efi_boot_services*boot;
	efi_hii_database_protocol*database;
	efi_form_browser2_protocol*browser;
	efi_hii_config_routing_protocol*routing;
	unsigned failures;
}probe;

static probe state;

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

#ifdef FORM_BROWSER_CALLBACK_PROBE
static const char16*find_text(const char16*text,const char16*needle){
	for(;*text;text++){
		size_t i=0;
		while(needle[i]&&text[i]==needle[i])i++;
		if(!needle[i])return text;
	}
	return NULL;
}
#endif

static void print(const char16*text){
	(void)state.system->con_stdout->output_string(state.system->con_stdout,(char16*)text);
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

static bool check(bool condition,const char16*message){
	if(condition)return true;
	state.failures++;
	print(L"EFI FormBrowser2 guest failure: ");
	print(message);
	print(L"\r\n");
	return false;
}

static efi_status finish(const char16*success){
	if(state.failures){
		print(L"EFI FormBrowser2 guest failures: ");
		number(state.failures);
		print(L"\r\n");
		return EFI_ABORTED;
	}
	print(success);
	print(L"\r\n");
	return EFI_SUCCESS;
}

static bool protocol_layout(void){
	static const efi_guid browser_guid=EFI_FORM_BROWSER2_PROTOCOL_GUID;
	static const efi_guid routing_guid=EFI_HII_CONFIG_ROUTING_PROTOCOL_GUID;
	check(state.boot->locate_proto(&browser_guid,NULL,(void**)&state.browser)==EFI_SUCCESS,
		L"LocateProtocol gEfiFormBrowser2ProtocolGuid");
	check(state.boot->locate_proto(&routing_guid,NULL,(void**)&state.routing)==EFI_SUCCESS,
		L"LocateProtocol gEfiHiiConfigRoutingProtocolGuid");
	if(!state.browser||!state.routing)return false;
	check(state.browser->send_form!=NULL&&state.browser->browser_callback!=NULL,
		L"FormBrowser2 exposes both function pointers");
	uintn_t browser=(uintn_t)state.browser,routing=(uintn_t)state.routing;
	bool layout=check(browser<routing||browser>=routing+sizeof(*state.routing),
		L"FormBrowser2 interface does not alias the ConfigRouting vtable");
	return layout&&state.browser->send_form&&state.browser->browser_callback;
}

#ifndef FORM_BROWSER_CALLBACK_PROBE
static void append(uint8_t*bytes,size_t*at,const void*source,size_t size){
	memcpy(bytes+*at,source,size);
	*at+=size;
}

static void question(
	uint8_t*bytes,size_t*at,uint8_t opcode,bool scope,size_t extra,
	efi_question_id id,efi_varstore_id store,uint16_t offset
){
	efi_ifr_op_header header={.opcode=opcode,.length=sizeof(header)+sizeof(efi_ifr_question_header)+extra,.scope=scope};
	efi_ifr_question_header body={
		.header={3,4},.question_id=id,.varstore_id=store,
		.varstore_info.var_offset=offset,
	};
	append(bytes,at,&header,sizeof(header));
	append(bytes,at,&body,sizeof(body));
}

static void numeric(uint8_t*bytes,size_t*at){
	static const uint8_t flags=EFI_IFR_NUMERIC_SIZE_1,minimum=0,maximum=99,step=1;
	question(bytes,at,EFI_IFR_NUMERIC_OP,false,4,1,1,0);
	append(bytes,at,&flags,1);
	append(bytes,at,&minimum,1);
	append(bytes,at,&maximum,1);
	append(bytes,at,&step,1);
}

static void checkbox(uint8_t*bytes,size_t*at){
	static const uint8_t flags=EFI_IFR_CHECKBOX_DEFAULT;
	question(bytes,at,EFI_IFR_CHECKBOX_OP,false,1,2,1,1);
	append(bytes,at,&flags,1);
}

static void one_of(uint8_t*bytes,size_t*at){
	static const uint8_t flags=EFI_IFR_NUMERIC_SIZE_1,minimum=0x20,maximum=0x21,step=1;
	question(bytes,at,EFI_IFR_ONE_OF_OP,true,4,3,1,2);
	append(bytes,at,&flags,1);
	append(bytes,at,&minimum,1);
	append(bytes,at,&maximum,1);
	append(bytes,at,&step,1);
	static const efi_ifr_op_header option={.opcode=EFI_IFR_ONE_OF_OPTION_OP,.length=7,0};
	static const efi_string_id titles[]={5,6};
	static const uint8_t option_flags[]={EFI_IFR_OPTION_DEFAULT,0},values[]={0x20,0x21};
	for(size_t i=0;i<2;i++){
		append(bytes,at,&option,sizeof(option));
		append(bytes,at,&titles[i],sizeof(titles[i]));
		append(bytes,at,&option_flags[i],1);
		static const uint8_t type=EFI_IFR_TYPE_NUM_SIZE_8;
		append(bytes,at,&type,1);
		append(bytes,at,&values[i],1);
	}
	static const efi_ifr_op_header end={EFI_IFR_END_OP,sizeof(end),0};
	append(bytes,at,&end,sizeof(end));
}

static void string(uint8_t*bytes,size_t*at){
	efi_ifr_string value={.header={EFI_IFR_STRING_OP,sizeof(value),0},.minimum=0,.maximum=1,.flags=0};
	value.question.header.prompt=7;
	value.question.header.help=8;
	value.question.question_id=4;
	value.question.varstore_id=1;
	value.question.varstore_info.var_offset=4;
	value.question.flags=0;
	append(bytes,at,&value,sizeof(value));
}

static void password(uint8_t*bytes,size_t*at){
	efi_ifr_password value={.header={EFI_IFR_PASSWORD_OP,sizeof(value),0},.minimum=0,.maximum=1};
	value.question.header.prompt=9;
	value.question.header.help=10;
	value.question.question_id=5;
	value.question.varstore_id=1;
	value.question.varstore_info.var_offset=8;
	value.question.flags=0;
	append(bytes,at,&value,sizeof(value));
}

static efi_status install_list(const efi_guid*list_guid,const efi_guid*set_guid,bool target,efi_hii_handle*handle){
	uint8_t bytes[512];
	efi_hii_package_list_header list={.guid=*list_guid};
	efi_hii_package_header package={.type=EFI_HII_PACKAGE_FORMS};
	size_t at=sizeof(list);
	append(bytes,&at,&package,sizeof(package));
	efi_ifr_form_set set={.header={EFI_IFR_FORM_SET_OP,sizeof(set),1},.title=1,.help=2};
	memcpy(set.guid,set_guid,sizeof(*set_guid));
	append(bytes,&at,&set,sizeof(set));
	if(target){
		static const char name[]="Config";
		efi_ifr_varstore_efi store={
			.header={EFI_IFR_VARSTORE_EFI_OP,sizeof(store)+sizeof(name),0},
			.id=1,.guid=STORE_GUID,.attributes=EFI_VARIABLE_BOOTSERVICE_ACCESS,.size=16,
		};
		append(bytes,&at,&store,sizeof(store));
		append(bytes,&at,name,sizeof(name));
	}
	efi_ifr_form form={.header={EFI_IFR_FORM_OP,sizeof(form),1},.id=1,.title=3};
	append(bytes,&at,&form,sizeof(form));
	if(target){
		numeric(bytes,&at);
		checkbox(bytes,&at);
		one_of(bytes,&at);
		string(bytes,&at);
		password(bytes,&at);
	}
	static const efi_ifr_op_header end={EFI_IFR_END_OP,sizeof(end),0};
	append(bytes,&at,&end,sizeof(end));
	append(bytes,&at,&end,sizeof(end));
	package.length=at-sizeof(list);
	memcpy(bytes+sizeof(list),&package,sizeof(package));
	uint32_t finish=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(finish);
	append(bytes,&at,&finish,sizeof(finish));
	list.length=at;
	memcpy(bytes,&list,sizeof(list));
	return state.database->new_package_list(state.database,(void*)bytes,NULL,handle);
}

static efi_status send_checks(void){
	static const efi_guid target_guid=TARGET_GUID,other_guid=OTHER_GUID;
	efi_hii_handle target=NULL,other=NULL,handles[2];
	efi_status status=install_list(&target_guid,&target_guid,true,&target);
	check(status==EFI_SUCCESS,L"install the target HII package list");
	status=install_list(&other_guid,&other_guid,false,&other);
	check(status==EFI_SUCCESS,L"install the nonmatching HII package list");
	if(!target||!other)return finish(L"EFI FormBrowser2 send fixture could not install forms");

	handles[0]=other;
	handles[1]=target;
	efi_browser_action_request action=EFI_BROWSER_ACTION_REQUEST_NONE;
	status=state.browser->send_form(state.browser,NULL,1,NULL,0,NULL,&action);
	check(status==EFI_INVALID_PARAMETER,L"SendForm rejects a null handle array");
	status=state.browser->send_form(state.browser,handles,0,NULL,0,NULL,&action);
	check(status==EFI_INVALID_PARAMETER,L"SendForm rejects a zero handle count");
	status=state.browser->send_form(state.browser,handles,33,NULL,0,NULL,&action);
	check(status==EFI_INVALID_PARAMETER,L"SendForm rejects a count above 32");
	efi_hii_handle bogus[]={other,(efi_hii_handle)(uintn_t)0x12345678};
	status=state.browser->send_form(state.browser,bogus,2,NULL,0,NULL,&action);
	check(status==EFI_INVALID_PARAMETER,L"SendForm validates every handle in the array");
	status=state.browser->send_form(state.browser,(efi_hii_handle*)(uintn_t)1,1,NULL,0,NULL,&action);
	check(status==EFI_INVALID_PARAMETER,L"SendForm rejects an unreadable handle array");
	status=state.browser->send_form(state.browser,&target,1,NULL,0,(void*)(uintn_t)1,&action);
	check(status==EFI_INVALID_PARAMETER,L"SendForm rejects an unreadable screen descriptor");
	status=state.browser->send_form(state.browser,&target,1,NULL,0,NULL,(void*)(uintn_t)1);
	check(status==EFI_INVALID_PARAMETER,L"SendForm rejects an unreadable action-request pointer");
	status=state.browser->send_form(state.browser,&target,1,(efi_guid*)(uintn_t)1,0,NULL,&action);
	check(status==EFI_INVALID_PARAMETER,L"SendForm rejects an unreadable FormSetGuid");
	char16 data[256];
	uintn_t size=sizeof(data);
	status=state.browser->browser_callback(state.browser,&size,data,true,NULL,NULL);
	check(status==EFI_NOT_READY,L"BrowserCallback before SendForm returns EFI_NOT_READY");

	print(L"EFI FormBrowser2 guest send ready\r\n");
	status=state.browser->send_form(state.browser,handles,2,NULL,0,NULL,&action);
	check(status==EFI_SUCCESS,L"guest SendForm returns after the callback fixture and submit");
	check(action==EFI_BROWSER_ACTION_REQUEST_SUBMIT,L"guest SendForm reports EFI_BROWSER_ACTION_REQUEST_SUBMIT");
	return finish(L"EFI FormBrowser2 guest send passed");
}

#else
static efi_status callback_checks(void){
	char16 data[256],name[4097];
	uintn_t size=sizeof(data);
	efi_status status;
	size=sizeof(data);
	status=state.browser->browser_callback(state.browser,(uintn_t*)1,data,false,NULL,NULL);
	check(status==EFI_INVALID_PARAMETER,L"BrowserCallback rejects an unreadable size pointer");
	status=state.browser->browser_callback(state.browser,&size,(efi_string)1,false,NULL,NULL);
	check(status==EFI_INVALID_PARAMETER,L"BrowserCallback rejects an unreadable data pointer");

	memset(name,'A',sizeof(name));
	status=state.browser->browser_callback(state.browser,&size,data,false,NULL,name);
	check(status==EFI_INVALID_PARAMETER,L"BrowserCallback rejects a non-NUL bounded name");

	status=state.browser->browser_callback(state.browser,&size,
		(efi_string)L"OFFSET=0&WIDTH=1",false,NULL,NULL);
	check(status==EFI_INVALID_PARAMETER,L"BrowserCallback rejects a range without VALUE");
	status=state.browser->browser_callback(state.browser,&size,
		(efi_string)L"OFFSET=0&WIDTH=1&VALUE=1",false,NULL,NULL);
	check(status==EFI_INVALID_PARAMETER,L"BrowserCallback rejects an odd VALUE digit");
	status=state.browser->browser_callback(state.browser,&size,
		(efi_string)L"OFFSET=0&WIDTH=1&VALUE=0c&trailing",false,NULL,NULL);
	check(status==EFI_INVALID_PARAMETER,L"BrowserCallback rejects trailing config garbage");
	status=state.browser->browser_callback(state.browser,&size,
		(efi_string)L"OFFSET=10&WIDTH=1&VALUE=01",false,NULL,NULL);
	check(status==EFI_DEVICE_ERROR,L"BrowserCallback rejects an offset outside the varstore");

	status=state.browser->browser_callback(state.browser,&size,
		(efi_string)L"OFFSET=0&WIDTH=1&VALUE=0c&OFFSET=8&WIDTH=4&VALUE=00790078",
		false,NULL,NULL);
	check(status==EFI_SUCCESS,L"BrowserCallback applies numeric and password ranges");
	size=sizeof(data);
	status=state.browser->browser_callback(state.browser,&size,data,true,NULL,NULL);
	check(status==EFI_SUCCESS&&size<=sizeof(data),L"BrowserCallback retrieves the edited body");
	if(!(status==EFI_SUCCESS&&size<=sizeof(data)))print(data);
	check(size<=sizeof(data)&&find_text(data,L"OFFSET=0&WIDTH=1&VALUE=0c")!=NULL,
		L"BrowserCallback retrieve preserves the numeric edit");
	check(size<=sizeof(data)&&find_text(data,L"OFFSET=8&WIDTH=4&VALUE=00000078")!=NULL,
		L"BrowserCallback terminates a full-width UCS-2 password");

	status=state.browser->browser_callback(state.browser,&size,
		(efi_string)L"OFFSET=4&WIDTH=4&VALUE=61616161",false,NULL,NULL);
	check(status==EFI_SUCCESS,L"BrowserCallback applies a full-width UCS-2 string");
	size=sizeof(data);
	status=state.browser->browser_callback(state.browser,&size,data,true,NULL,NULL);
	check(status==EFI_SUCCESS&&size<=sizeof(data)&&
		find_text(data,L"OFFSET=4&WIDTH=4&VALUE=00006161")!=NULL,
		L"BrowserCallback writes the missing UCS-2 terminator");

	size=sizeof(data);
	status=state.browser->browser_callback(state.browser,&size,
		(efi_string)L"OFFSET=0&WIDTH=1&VALUE=0c",false,NULL,NULL);
	check(status==EFI_SUCCESS,L"BrowserCallback allows a config body while SendForm is blocked");

	efi_hii_handle handles[8];
	uintn_t bytes=sizeof(handles);
	status=state.database->list_package_lists(state.database,EFI_HII_PACKAGE_FORMS,NULL,&bytes,handles);
	check(status==EFI_SUCCESS&&bytes/sizeof(handles[0])>=1,
		L"list_package_lists finds the live forms records");
	uintn_t count=bytes/sizeof(handles[0]);
	efi_browser_action_request action=EFI_BROWSER_ACTION_REQUEST_NONE;
	status=state.browser->send_form(state.browser,handles,count,NULL,0,NULL,&action);
	check(status==EFI_ACCESS_DENIED,L"a concurrent SendForm is rejected without deadlock");

	for(uintn_t i=0;i<count;i++)
		check(state.database->remove_package_list(state.database,handles[i])==EFI_SUCCESS,
			L"remove the active package list through the HII database ABI");
	size=sizeof(data);
	status=state.browser->browser_callback(state.browser,&size,data,true,NULL,NULL);
	check(status==EFI_SUCCESS&&size<=sizeof(data)&&
		find_text(data,L"OFFSET=0&WIDTH=1&VALUE=0c")!=NULL,
		L"BrowserCallback survives removal of the source package lists");
	return finish(L"EFI FormBrowser2 callback done");
}
#endif

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	if(!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	memset(&state,0,sizeof(state));
	state.system=system;
	state.boot=system->boot_services;
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID;
	if(state.boot->locate_proto(&database_guid,NULL,(void**)&state.database)!=EFI_SUCCESS)
		return EFI_NOT_READY;
	if(!protocol_layout())return finish(L"EFI FormBrowser2 send fixture cannot use the protocol");
#ifdef FORM_BROWSER_CALLBACK_PROBE
	return callback_checks();
#else
	return send_checks();
#endif
}
