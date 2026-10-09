/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

typedef enum protocol_handle_slot{
	HANDLE_SUBJECT,
	HANDLE_AGENT,
	HANDLE_RIVAL,
	HANDLE_CHILD,
	HANDLE_MULTIPLE,
	HANDLE_PATH_ROOT,
	HANDLE_PATH_LONG,
	HANDLE_PATH_FILTER,
	HANDLE_COUNT,
}protocol_handle_slot;

typedef enum protocol_guid_slot{
	GUID_MAIN,
	GUID_MARKER,
	GUID_FIRST,
	GUID_SECOND,
	GUID_THIRD,
	GUID_FOURTH,
	GUID_FIFTH,
	GUID_PATH_TARGET,
	GUID_ABSENT,
	GUID_COUNT,
}protocol_guid_slot;

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_handle handles[HANDLE_COUNT];
static efi_guid guids[GUID_COUNT];
static uint64_t values[GUID_COUNT],replacement,sentinel;
static void*main_interface;
static const char16*phase=L"initialization";
static const char16*failure=L"unexpected service status";
static efi_status actual_status=EFI_COMPROMISED_DATA,expected_status=EFI_SUCCESS;
static efi_event notify_event;
static volatile unsigned notify_calls;
static void*notify_registration;
static const efi_guid device_path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
static uint8_t root_path[sizeof(vendor_device_path)+sizeof(efi_device_path_protocol)];
static uint8_t long_path[2*sizeof(vendor_device_path)+sizeof(efi_device_path_protocol)];
static uint8_t filter_path[3*sizeof(vendor_device_path)+sizeof(efi_device_path_protocol)];

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t i=0;i<size;i++)output[i]=input[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*output=destination;
	for(size_t i=0;i<size;i++)output[i]=(uint8_t)value;
	return destination;
}

static bool status_is(efi_status actual,efi_status expected){
	if(actual==expected)return true;
	actual_status=actual;
	expected_status=expected;
	failure=L"unexpected service status";
	return false;
}

static bool valid(bool condition,const char16*message){
	if(condition)return true;
	actual_status=EFI_COMPROMISED_DATA;
	expected_status=EFI_SUCCESS;
	failure=message;
	return false;
}

static bool guid_equal(const efi_guid*left,const efi_guid*right){
	const uint8_t*a=(const uint8_t*)left,*b=(const uint8_t*)right;
	for(size_t i=0;i<sizeof(efi_guid);i++)if(a[i]!=b[i])return false;
	return true;
}

static bool free_result(void*buffer){
	if(!valid(buffer!=NULL,L"service did not allocate a result pool"))return false;
	if(!status_is(boot->free_pool((uint8_t*)buffer+1),EFI_INVALID_PARAMETER))return false;
	if(!status_is(boot->free_pool(buffer),EFI_SUCCESS))return false;
	return status_is(boot->free_pool(buffer),EFI_INVALID_PARAMETER);
}

static bool information_matches(const efi_open_proto_info*expected,uintn_t expected_count){
	efi_open_proto_info*buffer=NULL;
	uintn_t count=0;
	if(!status_is(boot->open_proto_info(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],&buffer,&count),EFI_SUCCESS))return false;
	bool matches=count==expected_count&&buffer!=NULL;
	for(uintn_t i=0;matches&&i<expected_count;i++){
		unsigned found=0;
		for(uintn_t j=0;j<count;j++){
			if(buffer[j].agent==expected[i].agent&&buffer[j].controller==expected[i].controller&&
				buffer[j].attrs==expected[i].attrs&&buffer[j].count==expected[i].count)found++;
		}
		if(found!=1)matches=false;
	}
	if(!free_result(buffer))return false;
	return valid(matches,L"OpenProtocolInformation metadata/count mismatch");
}

static bool open_mode(uint32_t attributes,efi_handle agent,efi_handle controller,efi_status expected){
	void*interface=&sentinel;
	efi_status status=boot->open_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],&interface,agent,controller,attributes);
	if(!status_is(status,expected))return false;
	void*wanted=&sentinel;
	if(attributes!=EFI_OPEN_PROTOCOL_TEST_PROTOCOL){
		if(expected==EFI_SUCCESS||expected==EFI_ALREADY_STARTED)wanted=main_interface;
		else if(expected==EFI_UNSUPPORTED)wanted=NULL;
	}
	return valid(interface==wanted,L"OpenProtocol changed or omitted Interface incorrectly");
}

static bool close_main(efi_handle agent,efi_handle controller){
	if(!status_is(boot->close_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],agent,controller),EFI_SUCCESS))return false;
	return status_is(boot->close_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],agent,controller),EFI_NOT_FOUND);
}

static bool low_mode_tests(void){
	phase=L"GET/TEST/BY_HANDLE accounting and one-call close";
	efi_handle agent=handles[HANDLE_AGENT];
	if(!open_mode(EFI_OPEN_PROTOCOL_GET_PROTOCOL,agent,NULL,EFI_SUCCESS)||
		!open_mode(EFI_OPEN_PROTOCOL_GET_PROTOCOL,agent,NULL,EFI_SUCCESS)||
		!open_mode(EFI_OPEN_PROTOCOL_BY_HANDLE_PROTOCOL,agent,NULL,EFI_SUCCESS))return false;
	void*untouched=&sentinel;
	if(!status_is(boot->open_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],&untouched,agent,NULL,EFI_OPEN_PROTOCOL_TEST_PROTOCOL),EFI_SUCCESS))
		return false;
	if(!valid(untouched==&sentinel,L"TEST_PROTOCOL overwrote Interface"))return false;
	if(!status_is(boot->open_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],NULL,agent,NULL,EFI_OPEN_PROTOCOL_TEST_PROTOCOL),EFI_SUCCESS))
		return false;
	if(!status_is(boot->open_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],(void**)1,agent,NULL,EFI_OPEN_PROTOCOL_TEST_PROTOCOL),EFI_SUCCESS))
		return false;
	efi_open_proto_info expected[]={
		{agent,NULL,EFI_OPEN_PROTOCOL_GET_PROTOCOL,2},
		{agent,NULL,EFI_OPEN_PROTOCOL_TEST_PROTOCOL,3},
		{agent,NULL,EFI_OPEN_PROTOCOL_BY_HANDLE_PROTOCOL,1},
	};
	if(!information_matches(expected,3)||!close_main(agent,NULL)||!information_matches(NULL,0))return false;
	phase=L"anonymous opens are not recorded";
	if(!open_mode(EFI_OPEN_PROTOCOL_GET_PROTOCOL,NULL,NULL,EFI_SUCCESS)||
		!open_mode(EFI_OPEN_PROTOCOL_TEST_PROTOCOL,NULL,NULL,EFI_SUCCESS)||
		!open_mode(EFI_OPEN_PROTOCOL_BY_HANDLE_PROTOCOL,NULL,NULL,EFI_SUCCESS))return false;
	return information_matches(NULL,0);
}

static bool mutation_denied(void){
	if(!status_is(boot->reinstall_proto_interface(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],main_interface,&replacement),EFI_ACCESS_DENIED))
		return false;
	return status_is(boot->uninstall_proto_interface(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],main_interface),EFI_ACCESS_DENIED);
}

static bool driver_mode_tests(void){
	phase=L"BY_DRIVER ownership, ALREADY_STARTED output and mutation protection";
	efi_handle agent=handles[HANDLE_AGENT],rival=handles[HANDLE_RIVAL],controller=handles[HANDLE_SUBJECT];
	if(!open_mode(EFI_OPEN_PROTOCOL_BY_DRIVER,agent,controller,EFI_SUCCESS)||
		!open_mode(EFI_OPEN_PROTOCOL_BY_DRIVER,agent,controller,EFI_ALREADY_STARTED)||
		!open_mode(EFI_OPEN_PROTOCOL_BY_DRIVER,rival,controller,EFI_ACCESS_DENIED)||!mutation_denied())return false;
	efi_open_proto_info expected={agent,controller,EFI_OPEN_PROTOCOL_BY_DRIVER,1};
	if(!information_matches(&expected,1)||!close_main(agent,controller))return false;
	phase=L"BY_DRIVER|EXCLUSIVE duplicates and competing agents";
	uint32_t attributes=EFI_OPEN_PROTOCOL_BY_DRIVER|EFI_OPEN_PROTOCOL_EXCLUSIVE;
	if(!open_mode(attributes,agent,controller,EFI_SUCCESS)||!open_mode(attributes,agent,controller,EFI_ALREADY_STARTED)||
		!open_mode(attributes,rival,controller,EFI_ACCESS_DENIED)||
		!open_mode(EFI_OPEN_PROTOCOL_BY_DRIVER,rival,controller,EFI_ACCESS_DENIED)||
		!open_mode(EFI_OPEN_PROTOCOL_EXCLUSIVE,rival,NULL,EFI_ACCESS_DENIED)||!mutation_denied())return false;
	expected.attrs=attributes;
	return information_matches(&expected,1)&&close_main(agent,controller)&&information_matches(NULL,0);
}

static bool exclusive_mode_tests(void){
	phase=L"EXCLUSIVE permits GET/TEST/BY_HANDLE/BY_CHILD while excluding drivers";
	efi_handle agent=handles[HANDLE_AGENT],rival=handles[HANDLE_RIVAL],child=handles[HANDLE_CHILD];
	if(!open_mode(EFI_OPEN_PROTOCOL_EXCLUSIVE,agent,NULL,EFI_SUCCESS)||
		!open_mode(EFI_OPEN_PROTOCOL_EXCLUSIVE,agent,NULL,EFI_ACCESS_DENIED)||
		!open_mode(EFI_OPEN_PROTOCOL_EXCLUSIVE,rival,NULL,EFI_ACCESS_DENIED)||
		!open_mode(EFI_OPEN_PROTOCOL_BY_DRIVER,rival,handles[HANDLE_SUBJECT],EFI_ACCESS_DENIED)||
		!open_mode(EFI_OPEN_PROTOCOL_GET_PROTOCOL,rival,NULL,EFI_SUCCESS)||
		!open_mode(EFI_OPEN_PROTOCOL_TEST_PROTOCOL,rival,NULL,EFI_SUCCESS)||
		!open_mode(EFI_OPEN_PROTOCOL_BY_HANDLE_PROTOCOL,rival,NULL,EFI_SUCCESS)||
		!open_mode(EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,rival,child,EFI_SUCCESS)||!mutation_denied())return false;
	efi_open_proto_info expected[]={
		{agent,NULL,EFI_OPEN_PROTOCOL_EXCLUSIVE,1},
		{rival,NULL,EFI_OPEN_PROTOCOL_GET_PROTOCOL,1},
		{rival,NULL,EFI_OPEN_PROTOCOL_TEST_PROTOCOL,1},
		{rival,NULL,EFI_OPEN_PROTOCOL_BY_HANDLE_PROTOCOL,1},
		{rival,child,EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,1},
	};
	if(!information_matches(expected,5)||!close_main(rival,NULL)||!close_main(rival,child)||!close_main(agent,NULL))return false;
	phase=L"BY_CHILD_CONTROLLER prevents replacing or removing its parent protocol";
	return open_mode(EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,agent,child,EFI_SUCCESS)&&mutation_denied()&&close_main(agent,child);
}

static bool mutation_tests(void){
	static const uint32_t attributes[]={
		EFI_OPEN_PROTOCOL_BY_HANDLE_PROTOCOL,EFI_OPEN_PROTOCOL_GET_PROTOCOL,EFI_OPEN_PROTOCOL_TEST_PROTOCOL,
	};
	phase=L"Reinstall discards non-owning open references";
	for(size_t i=0;i<sizeof(attributes)/sizeof(attributes[0]);i++)
		if(!open_mode(attributes[i],handles[HANDLE_AGENT],NULL,EFI_SUCCESS))return false;
	if(!status_is(boot->reinstall_proto_interface(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],main_interface,&replacement),EFI_SUCCESS))
		return false;
	main_interface=&replacement;
	if(!information_matches(NULL,0)||!open_mode(EFI_OPEN_PROTOCOL_GET_PROTOCOL,NULL,NULL,EFI_SUCCESS))return false;
	phase=L"Uninstall discards non-owning open references";
	for(size_t i=0;i<sizeof(attributes)/sizeof(attributes[0]);i++)
		if(!open_mode(attributes[i],handles[HANDLE_AGENT],NULL,EFI_SUCCESS))return false;
	if(!status_is(boot->uninstall_proto_interface(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],main_interface),EFI_SUCCESS))return false;
	if(!open_mode(EFI_OPEN_PROTOCOL_GET_PROTOCOL,handles[HANDLE_AGENT],NULL,EFI_UNSUPPORTED))return false;
	main_interface=&values[GUID_MAIN];
	if(!status_is(boot->install_proto_interface(&handles[HANDLE_SUBJECT],&guids[GUID_MAIN],efi_native_interface,main_interface),EFI_SUCCESS))
		return false;
	return information_matches(NULL,0);
}

static bool validation_tests(void){
	phase=L"Open/Close validation and absent protocol output";
	static const uint32_t owned_modes[]={
		EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,EFI_OPEN_PROTOCOL_BY_DRIVER,
		EFI_OPEN_PROTOCOL_EXCLUSIVE,EFI_OPEN_PROTOCOL_BY_DRIVER|EFI_OPEN_PROTOCOL_EXCLUSIVE,
	};
	for(size_t i=0;i<sizeof(owned_modes)/sizeof(owned_modes[0]);i++){
		if(!open_mode(owned_modes[i],NULL,handles[HANDLE_CHILD],EFI_INVALID_PARAMETER)||
			!open_mode(owned_modes[i],(efi_handle)1,handles[HANDLE_CHILD],EFI_INVALID_PARAMETER))return false;
		if(owned_modes[i]!=EFI_OPEN_PROTOCOL_EXCLUSIVE){
			if(!open_mode(owned_modes[i],handles[HANDLE_AGENT],NULL,EFI_INVALID_PARAMETER)||
				!open_mode(owned_modes[i],handles[HANDLE_AGENT],(efi_handle)1,EFI_INVALID_PARAMETER))return false;
		}
	}
	if(!open_mode(EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,handles[HANDLE_AGENT],handles[HANDLE_SUBJECT],EFI_INVALID_PARAMETER)||
		!open_mode(0,handles[HANDLE_AGENT],NULL,EFI_INVALID_PARAMETER)||
		!open_mode(EFI_OPEN_PROTOCOL_GET_PROTOCOL|EFI_OPEN_PROTOCOL_TEST_PROTOCOL,handles[HANDLE_AGENT],NULL,EFI_INVALID_PARAMETER)||
		!open_mode(UINT32_MAX,handles[HANDLE_AGENT],NULL,EFI_INVALID_PARAMETER))return false;
	void*interface=&sentinel;
	if(!status_is(boot->open_proto(NULL,&guids[GUID_MAIN],&interface,NULL,NULL,EFI_OPEN_PROTOCOL_GET_PROTOCOL),EFI_INVALID_PARAMETER)||
		!status_is(boot->open_proto((efi_handle)1,&guids[GUID_MAIN],&interface,NULL,NULL,EFI_OPEN_PROTOCOL_GET_PROTOCOL),EFI_INVALID_PARAMETER)||
		!status_is(boot->open_proto(handles[HANDLE_SUBJECT],NULL,&interface,NULL,NULL,EFI_OPEN_PROTOCOL_GET_PROTOCOL),EFI_INVALID_PARAMETER)||
		!status_is(boot->open_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],NULL,NULL,NULL,EFI_OPEN_PROTOCOL_GET_PROTOCOL),EFI_INVALID_PARAMETER)||
		!status_is(boot->open_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],(void**)1,NULL,NULL,EFI_OPEN_PROTOCOL_GET_PROTOCOL),EFI_INVALID_PARAMETER)||
		!valid(interface==&sentinel,L"invalid OpenProtocol changed Interface"))return false;
	if(!status_is(boot->open_proto(handles[HANDLE_SUBJECT],&guids[GUID_ABSENT],&interface,NULL,NULL,EFI_OPEN_PROTOCOL_GET_PROTOCOL),EFI_UNSUPPORTED)||
		!valid(interface==NULL,L"unsupported OpenProtocol did not clear Interface"))return false;
	if(!status_is(boot->close_proto(NULL,&guids[GUID_MAIN],handles[HANDLE_AGENT],NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->close_proto((efi_handle)1,&guids[GUID_MAIN],handles[HANDLE_AGENT],NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->close_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],NULL,NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->close_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],(efi_handle)1,NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->close_proto(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],handles[HANDLE_AGENT],(efi_handle)1),EFI_INVALID_PARAMETER)||
		!status_is(boot->close_proto(handles[HANDLE_SUBJECT],NULL,handles[HANDLE_AGENT],NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->close_proto(handles[HANDLE_SUBJECT],&guids[GUID_ABSENT],handles[HANDLE_AGENT],NULL),EFI_NOT_FOUND))return false;
	efi_open_proto_info*info=NULL;
	efi_guid**list=NULL;
	uintn_t count=0;
	if(!status_is(boot->open_proto_info(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],NULL,&count),EFI_INVALID_PARAMETER)||
		!status_is(boot->open_proto_info(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],&info,NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->open_proto_info(handles[HANDLE_SUBJECT],NULL,&info,&count),EFI_INVALID_PARAMETER)||
		!status_is(boot->open_proto_info(handles[HANDLE_SUBJECT],&guids[GUID_ABSENT],&info,&count),EFI_NOT_FOUND)||
		!status_is(boot->proto_per_handle(NULL,&list,&count),EFI_INVALID_PARAMETER)||
		!status_is(boot->proto_per_handle((efi_handle)1,&list,&count),EFI_INVALID_PARAMETER)||
		!status_is(boot->proto_per_handle(handles[HANDLE_SUBJECT],NULL,&count),EFI_INVALID_PARAMETER)||
		!status_is(boot->proto_per_handle(handles[HANDLE_SUBJECT],&list,NULL),EFI_INVALID_PARAMETER))return false;
	return information_matches(NULL,0);
}

static bool protocol_list(efi_handle handle,const protocol_guid_slot*expected,uintn_t expected_count){
	efi_guid**list=NULL;
	uintn_t count=0;
	if(!status_is(boot->proto_per_handle(handle,&list,&count),EFI_SUCCESS))return false;
	bool matches=list!=NULL&&count==expected_count;
	uintptr_t first=(uintptr_t)list+count*sizeof(*list),limit=first+count*sizeof(**list);
	for(uintn_t i=0;matches&&i<count;i++){
		uintptr_t address=(uintptr_t)list[i];
		if(address<first||address>limit-sizeof(**list))matches=false;
	}
	for(uintn_t i=0;matches&&i<expected_count;i++){
		unsigned found=0;
		for(uintn_t j=0;j<count;j++)if(guid_equal(list[j],&guids[expected[i]]))found++;
		if(found!=1)matches=false;
	}
	if(matches&&count){
		/* The returned GUIDs belong to the result pool, never the protocol database. */
		list[0]->data1^=UINT32_MAX;
		void*interface=NULL;
		if(!status_is(boot->handle_proto(handle,&guids[expected[0]],&interface),EFI_SUCCESS))matches=false;
		if(!status_is(boot->free_pool(list[0]),EFI_INVALID_PARAMETER))matches=false;
	}
	if(!free_result(list))return false;
	return valid(matches,L"ProtocolsPerHandle GUID values or single-pool ownership mismatch");
}

static void efiapi protocol_notify(efi_event event,void*context){
	if(event==notify_event&&context==&notify_calls)notify_calls++;
}

static bool multiple_interfaces_available(void){
	for(protocol_guid_slot slot=GUID_FIRST;slot<=GUID_FIFTH;slot++){
		void*interface=&sentinel;
		if(!status_is(boot->handle_proto(handles[HANDLE_MULTIPLE],&guids[slot],&interface),EFI_SUCCESS))return false;
		void*wanted=slot==GUID_FIFTH?NULL:&values[slot];
		if(!valid(interface==wanted,L"multiple operation lost an interface or NULL marker"))return false;
	}
	return true;
}

static efi_status uninstall_multiple(void){
	return boot->uninstall_multiple_proto_interfaces(
		handles[HANDLE_MULTIPLE],&guids[GUID_FIRST],&values[GUID_FIRST],&guids[GUID_SECOND],&values[GUID_SECOND],
		&guids[GUID_THIRD],&values[GUID_THIRD],&guids[GUID_FOURTH],&values[GUID_FOURTH],&guids[GUID_FIFTH],NULL,NULL
	);
}

static bool multiple_tests(void){
	phase=L"multiple install duplicate rollback has no notification or handle publication";
	if(!status_is(boot->create_event(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,protocol_notify,(void*)&notify_calls,&notify_event),EFI_SUCCESS)||
		!status_is(boot->register_proto_notify(&guids[GUID_FIRST],notify_event,&notify_registration),EFI_SUCCESS))return false;
	efi_handle rejected=NULL;
	efi_status status=boot->install_multiple_proto_interfaces(
		&rejected,&guids[GUID_FIRST],&values[GUID_FIRST],&guids[GUID_FIRST],&values[GUID_SECOND],NULL
	);
	if(!status_is(status,EFI_INVALID_PARAMETER)||!valid(!rejected&&!notify_calls,L"rejected install published a handle or notification"))
		return false;
	void*interface=NULL;
	if(!status_is(boot->locate_proto(&guids[GUID_FIRST],NULL,&interface),EFI_NOT_FOUND))return false;
	rejected=handles[HANDLE_SUBJECT];
	status=boot->install_multiple_proto_interfaces(
		&rejected,&guids[GUID_FIRST],&values[GUID_FIRST],&guids[GUID_MAIN],main_interface,NULL
	);
	if(!status_is(status,EFI_INVALID_PARAMETER)||
		!valid(rejected==handles[HANDLE_SUBJECT]&&!notify_calls,L"existing handle changed or rejected install notified"))return false;
	if(!status_is(boot->locate_proto(&guids[GUID_FIRST],NULL,&interface),EFI_NOT_FOUND)||
		!status_is(boot->install_multiple_proto_interfaces(NULL,&guids[GUID_FIRST],&values[GUID_FIRST],NULL),EFI_INVALID_PARAMETER))return false;
	phase=L"five-pair multiple install uses AAPCS64 stack arguments and a NULL-interface marker";
	status=boot->install_multiple_proto_interfaces(
		&handles[HANDLE_MULTIPLE],&guids[GUID_FIRST],&values[GUID_FIRST],&guids[GUID_SECOND],&values[GUID_SECOND],
		&guids[GUID_THIRD],&values[GUID_THIRD],&guids[GUID_FOURTH],&values[GUID_FOURTH],&guids[GUID_FIFTH],NULL,NULL
	);
	if(!status_is(status,EFI_SUCCESS)||!valid(handles[HANDLE_MULTIPLE]&&notify_calls==1,L"successful multiple install did not publish exactly once")||
		!multiple_interfaces_available())return false;
	static const protocol_guid_slot expected[]={GUID_FIRST,GUID_SECOND,GUID_THIRD,GUID_FOURTH,GUID_FIFTH};
	if(!protocol_list(handles[HANDLE_MULTIPLE],expected,5))return false;
	phase=L"multiple uninstall duplicate and mismatched-interface rollback";
	status=boot->uninstall_multiple_proto_interfaces(
		handles[HANDLE_MULTIPLE],&guids[GUID_FIRST],&values[GUID_FIRST],&guids[GUID_FIRST],&values[GUID_FIRST],NULL
	);
	if(!status_is(status,EFI_INVALID_PARAMETER)||!multiple_interfaces_available())return false;
	status=boot->uninstall_multiple_proto_interfaces(
		handles[HANDLE_MULTIPLE],&guids[GUID_FIRST],&values[GUID_FIRST],&guids[GUID_SECOND],&replacement,NULL
	);
	if(!status_is(status,EFI_INVALID_PARAMETER)||!multiple_interfaces_available()||
		!valid(notify_calls==1,L"rejected multiple uninstall produced a partial reinstall notification"))return false;
	phase=L"multiple uninstall blocked by a child reference remains atomic";
	if(!status_is(boot->open_proto(
		handles[HANDLE_MULTIPLE],&guids[GUID_THIRD],&interface,handles[HANDLE_AGENT],handles[HANDLE_CHILD],EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER
	),EFI_SUCCESS)||!status_is(uninstall_multiple(),EFI_INVALID_PARAMETER)||!multiple_interfaces_available())return false;
	if(!status_is(boot->close_proto(handles[HANDLE_MULTIPLE],&guids[GUID_THIRD],handles[HANDLE_AGENT],handles[HANDLE_CHILD]),EFI_SUCCESS))return false;
	phase=L"five-pair multiple uninstall and invalidated final handle";
	if(!status_is(uninstall_multiple(),EFI_SUCCESS)||
		!status_is(boot->open_proto(handles[HANDLE_MULTIPLE],&guids[GUID_FIRST],&interface,NULL,NULL,EFI_OPEN_PROTOCOL_GET_PROTOCOL),EFI_INVALID_PARAMETER))
		return false;
	handles[HANDLE_MULTIPLE]=NULL;
	return true;
}

static void initialize_path(uint8_t*path,unsigned nodes,uint32_t identity){
	for(unsigned i=0;i<nodes;i++){
		vendor_device_path node={
			.header={DEVICE_PATH_TYPE_HARDWARE_DEVICE,DEVICE_PATH_SUB_TYPE_VENDOR,sizeof(vendor_device_path)},
			.guid={identity+i,0x1537,0x48BD,{0x92,0xB5,0x71,0x46,0x86,0xF8,0x39,0x11}},
		};
		memcpy(path+i*sizeof(node),&node,sizeof(node));
	}
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	memcpy(path+nodes*sizeof(vendor_device_path),&end,sizeof(end));
}

static bool path_tests(void){
	phase=L"LocateDevicePath longest node-boundary prefix and protocol filtering";
	uint8_t incoming[4*sizeof(vendor_device_path)+sizeof(efi_device_path_protocol)];
	uint8_t unknown[sizeof(vendor_device_path)+sizeof(efi_device_path_protocol)];
	initialize_path(root_path,1,0x88400000);
	initialize_path(long_path,2,0x88400000);
	initialize_path(filter_path,3,0x88400000);
	initialize_path(incoming,4,0x88400000);
	initialize_path(unknown,1,0x99500000);
	if(!status_is(boot->install_multiple_proto_interfaces(
		&handles[HANDLE_PATH_ROOT],&device_path_guid,root_path,&guids[GUID_PATH_TARGET],&values[GUID_FIRST],NULL
	),EFI_SUCCESS)||!status_is(boot->install_multiple_proto_interfaces(
		&handles[HANDLE_PATH_LONG],&device_path_guid,long_path,&guids[GUID_PATH_TARGET],&values[GUID_SECOND],NULL
	),EFI_SUCCESS)||!status_is(boot->install_multiple_proto_interfaces(
		&handles[HANDLE_PATH_FILTER],&device_path_guid,filter_path,&guids[GUID_MARKER],NULL,NULL
	),EFI_SUCCESS))return false;
	efi_device_path_protocol*remaining=(efi_device_path_protocol*)incoming;
	efi_handle device=NULL;
	if(!status_is(boot->locate_device_path(&guids[GUID_PATH_TARGET],&remaining,&device),EFI_SUCCESS)||
		!valid(device==handles[HANDLE_PATH_LONG]&&(uint8_t*)remaining==incoming+2*sizeof(vendor_device_path),L"wrong longest matching device path"))
		return false;
	remaining=(efi_device_path_protocol*)incoming;
	if(!status_is(boot->locate_device_path(&guids[GUID_MARKER],&remaining,&device),EFI_SUCCESS)||
		!valid(device==handles[HANDLE_PATH_FILTER]&&(uint8_t*)remaining==incoming+3*sizeof(vendor_device_path),L"target-protocol filtering failed"))
		return false;
	remaining=(efi_device_path_protocol*)root_path;
	if(!status_is(boot->locate_device_path(&guids[GUID_PATH_TARGET],&remaining,&device),EFI_SUCCESS)||
		!valid(device==handles[HANDLE_PATH_ROOT]&&(uint8_t*)remaining==root_path+sizeof(vendor_device_path),L"exact path did not advance to END"))
		return false;
	remaining=(efi_device_path_protocol*)unknown;
	if(!status_is(boot->locate_device_path(&guids[GUID_PATH_TARGET],&remaining,&device),EFI_NOT_FOUND))return false;
	phase=L"LocateDevicePath validates path nodes and user output pointers";
	efi_device_path_protocol malformed={DEVICE_PATH_TYPE_HARDWARE_DEVICE,DEVICE_PATH_SUB_TYPE_VENDOR,3};
	remaining=&malformed;
	if(!status_is(boot->locate_device_path(&guids[GUID_PATH_TARGET],&remaining,&device),EFI_INVALID_PARAMETER))return false;
	remaining=(efi_device_path_protocol*)1;
	if(!status_is(boot->locate_device_path(&guids[GUID_PATH_TARGET],&remaining,&device),EFI_INVALID_PARAMETER))return false;
	remaining=(efi_device_path_protocol*)incoming;
	if(!status_is(boot->locate_device_path(NULL,&remaining,&device),EFI_INVALID_PARAMETER)||
		!status_is(boot->locate_device_path(&guids[GUID_PATH_TARGET],NULL,&device),EFI_INVALID_PARAMETER)||
		!status_is(boot->locate_device_path(&guids[GUID_PATH_TARGET],&remaining,NULL),EFI_INVALID_PARAMETER)||
		!status_is(boot->locate_device_path(&guids[GUID_PATH_TARGET],&remaining,(efi_handle*)1),EFI_INVALID_PARAMETER)||
		!valid((uint8_t*)remaining==incoming,L"bad device output changed the remaining path"))return false;
	phase=L"duplicate device path rejects every multiple-install pair before notification";
	efi_handle rejected=NULL;
	unsigned before=notify_calls;
	efi_status status=boot->install_multiple_proto_interfaces(
		&rejected,&guids[GUID_FIRST],&values[GUID_FIRST],&device_path_guid,root_path,NULL
	);
	if(!status_is(status,EFI_ALREADY_STARTED)||!valid(!rejected&&notify_calls==before,L"duplicate path published a partial handle or notification"))
		return false;
	void*interface=NULL;
	if(!status_is(boot->locate_proto(&guids[GUID_FIRST],NULL,&interface),EFI_NOT_FOUND))return false;
	return true;
}

static bool cleanup(void){
	phase=L"final protocol and event cleanup";
	if(!status_is(boot->close_event(notify_event),EFI_SUCCESS))return false;
	notify_event=NULL;
	if(!status_is(boot->uninstall_multiple_proto_interfaces(
		handles[HANDLE_PATH_ROOT],&device_path_guid,root_path,&guids[GUID_PATH_TARGET],&values[GUID_FIRST],NULL
	),EFI_SUCCESS)||!status_is(boot->uninstall_multiple_proto_interfaces(
		handles[HANDLE_PATH_LONG],&device_path_guid,long_path,&guids[GUID_PATH_TARGET],&values[GUID_SECOND],NULL
	),EFI_SUCCESS)||!status_is(boot->uninstall_multiple_proto_interfaces(
		handles[HANDLE_PATH_FILTER],&device_path_guid,filter_path,&guids[GUID_MARKER],NULL,NULL
	),EFI_SUCCESS))return false;
	if(!status_is(boot->uninstall_proto_interface(handles[HANDLE_SUBJECT],&guids[GUID_MAIN],main_interface),EFI_SUCCESS))return false;
	for(protocol_handle_slot slot=HANDLE_SUBJECT;slot<=HANDLE_CHILD;slot++)
		if(!status_is(boot->uninstall_proto_interface(handles[slot],&guids[GUID_MARKER],NULL),EFI_SUCCESS))return false;
	return true;
}

static void output_hex(efi_status value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[2+i]=digits[(value>>(60-i*4))&15];
	(void)system_table->con_stdout->output_string(system_table->con_stdout,text);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	system_table=system;
	boot=system->boot_services;
	for(protocol_guid_slot slot=GUID_MAIN;slot<GUID_COUNT;slot++){
		guids[slot]=(efi_guid){0xBDA10000+(uint32_t)slot,0x95AC,0x439F,{0x9B,0x54,0x51,0xC1,0xDF,0x2E,0x91,0x37}};
		values[slot]=UINT64_C(0xA1B20000)+(uint64_t)slot;
	}
	for(protocol_handle_slot slot=HANDLE_SUBJECT;slot<=HANDLE_CHILD;slot++){
		if(!status_is(boot->install_proto_interface(&handles[slot],&guids[GUID_MARKER],efi_native_interface,NULL),EFI_SUCCESS))goto failed;
	}
	main_interface=&values[GUID_MAIN];
	if(!status_is(boot->install_proto_interface(&handles[HANDLE_SUBJECT],&guids[GUID_MAIN],efi_native_interface,main_interface),EFI_SUCCESS))
		goto failed;
	static const protocol_guid_slot initial[]={GUID_MARKER,GUID_MAIN};
	phase=L"ProtocolsPerHandle copied GUIDs and pool provenance";
	if(!protocol_list(handles[HANDLE_SUBJECT],initial,2)||!validation_tests()||!low_mode_tests()||!driver_mode_tests()||
		!exclusive_mode_tests()||!mutation_tests()||!multiple_tests()||!path_tests()||!cleanup())goto failed;
	return system->con_stdout->output_string(system->con_stdout,L"EFI protocol service probe passed\r\n");
failed:
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI protocol probe failed: ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)phase);
	(void)system->con_stdout->output_string(system->con_stdout,L"; ");
	(void)system->con_stdout->output_string(system->con_stdout,(char16*)failure);
	(void)system->con_stdout->output_string(system->con_stdout,L"; actual ");
	output_hex(actual_status);
	(void)system->con_stdout->output_string(system->con_stdout,L" expected ");
	output_hex(expected_status);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	return EFI_COMPROMISED_DATA;
}
