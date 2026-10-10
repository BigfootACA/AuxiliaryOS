/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_package_list.h>
#include<limits.h>

typedef enum database_probe_value{
	PROBE_ORIGINAL=0x13572468,
	PROBE_UPDATED=0x24681357,
	PROBE_SECOND=0x10203040,
	PROBE_EXPORT_UPDATE=0x76543210,
	PROBE_PACKAGE_TYPE=EFI_HII_PACKAGE_TYPE_SYSTEM_BEGIN,
}database_probe_value;

typedef struct probe_guid_package{
	uint32_t header;
	efi_guid guid;
	uint32_t value;
}__attribute__((packed)) probe_guid_package;

typedef struct probe_package_list{
	efi_hii_package_list_header header;
	probe_guid_package first;
	probe_guid_package second;
	uint32_t end;
}__attribute__((packed)) probe_package_list;

typedef struct probe_update_list{
	efi_hii_package_list_header header;
	probe_guid_package first;
	uint32_t end;
}__attribute__((packed)) probe_update_list;

typedef struct probe_keyboard_list{
	efi_hii_package_list_header header;
	efi_hii_keyboard_package_hdr package;
	uint16_t length;
	efi_guid guid;
	uint32_t offset;
	uint8_t count;
	efi_key_descriptor descriptor;
	uint16_t descriptions;
	uint32_t end;
}__attribute__((packed)) probe_keyboard_list;

static efi_boot_services*boot;
static efi_system_table*system_table;
static efi_hii_database_protocol*database;
static efi_hii_handle handle;
static efi_handle notify_handle,once_handle;
static unsigned new_calls,remove_calls,add_calls,export_calls,once_calls;
static bool callback_failed,export_update;
static const char16*phase=L"initialize";
static const efi_guid list_guid={0x33cb7801,0xc708,0x429a,{0xa6,0x9a,0xec,0x3d,0x75,0xae,0x68,0x84}};
static const efi_guid first_guid={0x27eae9e3,0x31bc,0x4a30,{0x93,0xe2,0x4e,0xb8,0x6a,0x23,0x1f,0x27}};
static const efi_guid second_guid={0x2b5a8593,0x73ef,0x4342,{0x82,0x45,0xda,0xc5,0x17,0xf7,0x6b,0xa5}};
static probe_update_list update;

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

static bool equal(const void*a,const void*b,size_t size){
	const uint8_t*x=a,*y=b;
	for(size_t i=0;i<size;i++)if(x[i]!=y[i])return false;
	return true;
}

static uint32_t package_word(uint8_t type,size_t size){
	return (uint32_t)type<<EFI_HII_PACKAGE_TYPE_SHIFT|(uint32_t)size;
}

static void print_number(unsigned number){
	char16 text[16]={0};
	unsigned at=14;
	do{
		text[at--]='0'+number%10;
		number/=10;
	}while(number);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,text+at+1);
}

static efi_status failure(const char16*message,unsigned line){
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"EFI HII database failure: ");
	(void)system_table->con_stdout->output_string(system_table->con_stdout,(char16*)message);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L" line ");
	print_number(line);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L" new/once/error ");
	print_number(new_calls);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"/");
	print_number(once_calls);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"/");
	print_number(callback_failed);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"\r\n");
	return EFI_ABORTED;
}

#define REQUIRE(_condition) do{if(!(_condition))return failure(phase,__LINE__);}while(0)

static efi_status efiapi once_notify(
	uint8_t type,const efi_guid*guid,const efi_hii_package_header*package,
	efi_hii_handle list,efi_hii_database_notify_type action
){
	(void)type;
	(void)guid;
	(void)package;
	(void)list;
	(void)action;
	once_calls++;
	if(database->unregister_package_notify(database,once_handle)!=EFI_SUCCESS)callback_failed=true;
	return EFI_SUCCESS;
}

static efi_status efiapi package_notify(
	uint8_t type,const efi_guid*guid,const efi_hii_package_header*package,
	efi_hii_handle list,efi_hii_database_notify_type action
){
#ifdef EFI_HII_DATABASE_FAULT
	(void)type;
	(void)guid;
	(void)package;
	(void)list;
	(void)action;
	*(volatile uint64_t*)0=1;
	return EFI_SUCCESS;
#else
	probe_guid_package copy;
	memcpy(&copy,package,sizeof(copy));
	if(type!=EFI_HII_PACKAGE_TYPE_GUID||!guid||!equal(guid,&copy.guid,sizeof(*guid))||!list||
		copy.header!=package_word(type,sizeof(copy)))callback_failed=true;
	void*pool=NULL;
	if(boot->alloc_pool(efi_bs_data,32,&pool)!=EFI_SUCCESS||boot->free_pool(pool)!=EFI_SUCCESS)callback_failed=true;
	if(boot->free_pool((void*)package)!=EFI_INVALID_PARAMETER||
		boot->free_pages((efi_address){.uintn=(uintn_t)package},1)!=EFI_INVALID_PARAMETER)callback_failed=true;
	efi_handle driver=NULL;
	if(database->get_package_list_handle(database,list,&driver)!=EFI_SUCCESS)callback_failed=true;
	uintn_t length=sizeof(efi_hii_handle)*4;
	efi_hii_handle lists[4];
	if(database->list_package_lists(database,EFI_HII_PACKAGE_TYPE_GUID,guid,&length,lists)!=EFI_SUCCESS||!length)callback_failed=true;
	switch(action){
		case EFI_HII_DATABASE_NOTIFY_NEW_PACK:new_calls++;break;
		case EFI_HII_DATABASE_NOTIFY_REMOVE_PACK:remove_calls++;break;
		case EFI_HII_DATABASE_NOTIFY_ADD_PACK:add_calls++;break;
		case EFI_HII_DATABASE_NOTIFY_EXPORT_PACK:
			export_calls++;
			if(export_update){
				export_update=false;
				update.first.value=PROBE_EXPORT_UPDATE;
				if(database->update_package_list(database,list,&update.header)!=EFI_SUCCESS)callback_failed=true;
			}
			break;
		default:callback_failed=true;break;
	}
	/* Notification return values do not cancel a successful database operation. */
	return EFI_DEVICE_ERROR;
#endif
}

static bool exported_values(const uint8_t*bytes,size_t length,uint32_t first,uint32_t second){
	efi_hii_package_list_header header;
	if(length<sizeof(header))return false;
	memcpy(&header,bytes,sizeof(header));
	if(header.length!=length||!equal(&header.guid,&list_guid,sizeof(list_guid)))return false;
	bool a=false,b=false;
	for(size_t at=sizeof(header);at+sizeof(uint32_t)<=length;){
		uint32_t word;
		memcpy(&word,bytes+at,sizeof(word));
		size_t size=word&EFI_HII_PACKAGE_LENGTH_MASK;
		uint8_t type=word>>EFI_HII_PACKAGE_TYPE_SHIFT;
		if(size<sizeof(word)||size>length-at)return false;
		if(type==EFI_HII_PACKAGE_TYPE_GUID){
			probe_guid_package package;
			if(size!=sizeof(package))return false;
			memcpy(&package,bytes+at,sizeof(package));
			if(equal(&package.guid,&first_guid,sizeof(first_guid)))a=package.value==first;
			if(equal(&package.guid,&second_guid,sizeof(second_guid)))b=package.value==second;
		}
		at+=size;
	}
	return a&&b;
}

static efi_status keyboard_test(void){
	phase=L"keyboard layouts and event";
	probe_keyboard_list list;
	memset(&list,0,sizeof(list));
	list.header.guid=second_guid;
	list.header.length=sizeof(list);
	list.package.header.length=sizeof(list)-sizeof(list.header)-sizeof(list.end);
	list.package.header.type=EFI_HII_PACKAGE_KEYBOARD_LAYOUT;
	list.package.count=1;
	list.length=sizeof(efi_hii_keyboard_layout)+sizeof(efi_key_descriptor)+sizeof(uint16_t);
	list.guid=first_guid;
	list.offset=sizeof(efi_hii_keyboard_layout)+sizeof(efi_key_descriptor);
	list.count=1;
	list.descriptor.key=efi_key_a0;
	list.descriptor.unicode='x';
	list.descriptor.shifted='X';
	list.end=package_word(EFI_HII_PACKAGE_END,sizeof(list.end));
	efi_hii_handle layout_handle=NULL;
	REQUIRE(database->new_package_list(database,&list.header,NULL,&layout_handle)==EFI_SUCCESS);
	uint16_t size=0;
	REQUIRE(database->find_keyboard_layouts(database,&size,NULL)==EFI_BUFFER_TOO_SMALL&&size==sizeof(efi_guid));
	efi_guid guid;
	REQUIRE(database->find_keyboard_layouts(database,&size,&guid)==EFI_SUCCESS&&equal(&guid,&first_guid,sizeof(guid)));
	size=0;
	REQUIRE(database->get_keyboard_layout(database,&first_guid,&size,NULL)==EFI_BUFFER_TOO_SMALL&&size==list.length);
	uint8_t layout[128];
	REQUIRE(database->get_keyboard_layout(database,&first_guid,&size,(void*)layout)==EFI_SUCCESS&&equal(layout,&list.length,size));
	static const efi_guid changed=EFI_HII_SET_KEYBOARD_LAYOUT_EVENT_GUID;
	efi_event event=NULL;
	REQUIRE(boot->create_event_ex(0,TPL_CALLBACK,NULL,NULL,&changed,&event)==EFI_SUCCESS);
	REQUIRE(boot->check_event(event)==EFI_NOT_READY);
	REQUIRE(database->set_keyboard_layout(database,&first_guid)==EFI_SUCCESS&&boot->check_event(event)==EFI_SUCCESS);
	REQUIRE(database->set_keyboard_layout(database,NULL)==EFI_INVALID_PARAMETER);
	REQUIRE(database->set_keyboard_layout(database,&list_guid)==EFI_NOT_FOUND);
	size=sizeof(layout);
	REQUIRE(database->get_keyboard_layout(database,NULL,&size,(void*)layout)==EFI_SUCCESS&&size==list.length);
	REQUIRE(database->remove_package_list(database,layout_handle)==EFI_SUCCESS);
	size=0;
	REQUIRE(database->find_keyboard_layouts(database,&size,NULL)==EFI_NOT_FOUND);
	size=sizeof(layout);
	REQUIRE(database->get_keyboard_layout(database,NULL,&size,(void*)layout)==EFI_SUCCESS);
	REQUIRE(boot->close_event(event)==EFI_SUCCESS);
	list.package.count=2;
	REQUIRE(database->new_package_list(database,&list.header,NULL,&layout_handle)==EFI_INVALID_PARAMETER);
	return EFI_SUCCESS;
}

static efi_status device_path_test(void){
	phase=L"driver handle DevicePath package";
	struct{
		vendor_device_path vendor;
		efi_device_path_protocol end;
	}__attribute__((packed)) path={
		{{HARDWARE_DEVICE_PATH,HW_VENDOR_DP,sizeof(vendor_device_path)},list_guid},
		{DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(efi_device_path_protocol)},
	};
	static const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
	efi_handle driver=NULL;
	REQUIRE(boot->install_proto_interface(&driver,&path_guid,efi_native_interface,&path)==EFI_SUCCESS);
	probe_update_list list=update;
	list.header.guid=second_guid;
	efi_hii_handle record=NULL;
	REQUIRE(database->new_package_list(database,&list.header,driver,&record)==EFI_SUCCESS);
	uintn_t size=0;
	REQUIRE(database->export_package_lists(database,record,&size,NULL)==EFI_BUFFER_TOO_SMALL&&
		size==sizeof(list)+sizeof(uint32_t)+sizeof(path));
	uint8_t buffer[256];
	size=sizeof(buffer);
	REQUIRE(database->export_package_lists(database,record,&size,(void*)buffer)==EFI_SUCCESS);
	uint32_t word;
	memcpy(&word,buffer+sizeof(list)-sizeof(uint32_t),sizeof(word));
	REQUIRE(word==package_word(EFI_HII_PACKAGE_DEVICE_PATH,sizeof(uint32_t)+sizeof(path)));
	REQUIRE(equal(buffer+sizeof(list),&path,sizeof(path)));
	REQUIRE(database->remove_package_list(database,record)==EFI_SUCCESS);
	REQUIRE(boot->uninstall_proto_interface(driver,&path_guid,&path)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	system_table=system;
	boot=system->boot_services;
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&database_guid,NULL,(void**)&database)==EFI_SUCCESS&&database);
	probe_package_list list;
	memset(&list,0,sizeof(list));
	list.header.guid=list_guid;
	list.header.length=sizeof(list);
	list.first=(probe_guid_package){package_word(EFI_HII_PACKAGE_TYPE_GUID,sizeof(list.first)),first_guid,PROBE_ORIGINAL};
	list.second=(probe_guid_package){package_word(EFI_HII_PACKAGE_TYPE_GUID,sizeof(list.second)),second_guid,PROBE_SECOND};
	list.end=package_word(EFI_HII_PACKAGE_END,sizeof(list.end));
	update.header=list.header;
	update.header.length=sizeof(update);
	update.first=list.first;
	update.end=list.end;
	phase=L"parameter validation and notifications";
	uintn_t length=0;
	REQUIRE(database->list_package_lists(database,EFI_HII_PACKAGE_TYPE_ALL,NULL,&length,NULL)==EFI_NOT_FOUND);
	REQUIRE(database->list_package_lists(database,EFI_HII_PACKAGE_TYPE_GUID,NULL,&length,NULL)==EFI_INVALID_PARAMETER);
	REQUIRE(database->list_package_lists(database,EFI_HII_PACKAGE_TYPE_ALL,&first_guid,&length,NULL)==EFI_INVALID_PARAMETER);
	REQUIRE(database->new_package_list(database,NULL,NULL,&handle)==EFI_INVALID_PARAMETER);
	REQUIRE(database->new_package_list(database,&list.header,NULL,NULL)==EFI_INVALID_PARAMETER);
	REQUIRE(database->new_package_list(database,&list.header,(efi_handle)1,&handle)==EFI_INVALID_PARAMETER);
	REQUIRE(database->register_package_notify(database,EFI_HII_PACKAGE_TYPE_GUID,&first_guid,NULL,
		EFI_HII_DATABASE_NOTIFY_NEW_PACK,&notify_handle)==EFI_INVALID_PARAMETER);
	REQUIRE(database->register_package_notify(database,EFI_HII_PACKAGE_TYPE_ALL,&first_guid,package_notify,
		EFI_HII_DATABASE_NOTIFY_NEW_PACK,&notify_handle)==EFI_INVALID_PARAMETER);
	efi_status status=database->register_package_notify(
		database,EFI_HII_PACKAGE_TYPE_GUID,NULL,package_notify,
		EFI_HII_DATABASE_NOTIFY_NEW_PACK|EFI_HII_DATABASE_NOTIFY_REMOVE_PACK|EFI_HII_DATABASE_NOTIFY_ADD_PACK|
		EFI_HII_DATABASE_NOTIFY_EXPORT_PACK,&notify_handle
	);
	REQUIRE(status==EFI_SUCCESS);
	status=database->register_package_notify(
		database,EFI_HII_PACKAGE_TYPE_GUID,NULL,once_notify,EFI_HII_DATABASE_NOTIFY_NEW_PACK,&once_handle
	);
	REQUIRE(status==EFI_SUCCESS);
	phase=L"new packages and copied ownership";
	static const uintn_t readonly=0;
	REQUIRE(database->new_package_list(database,&list.header,NULL,(void*)&readonly)==EFI_INVALID_PARAMETER);
	REQUIRE(database->new_package_list((void*)(uintn_t)1,&list.header,NULL,&handle)==EFI_INVALID_PARAMETER);
	REQUIRE(database->new_package_list(database,&list.header,image,&handle)==EFI_SUCCESS&&handle);
#ifdef EFI_HII_DATABASE_FAULT
	return EFI_COMPROMISED_DATA;
#else
	REQUIRE(new_calls==2&&once_calls==1&&!callback_failed);
	efi_hii_handle rejected=(void*)UINTN_MAX;
	REQUIRE(database->new_package_list(database,&list.header,image,&rejected)==EFI_INVALID_PARAMETER&&rejected==(void*)UINTN_MAX);
	list.first.value=0;
	list.second.value=0;
	static const efi_guid image_path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
	efi_device_path_protocol*image_path=NULL;
	REQUIRE(boot->handle_proto(image,&image_path_guid,(void**)&image_path)==EFI_SUCCESS&&image_path);
	size_t image_path_size=0;
	for(;;){
		efi_device_path_protocol node;
		memcpy(&node,(const uint8_t*)image_path+image_path_size,sizeof(node));
		REQUIRE(node.length>=sizeof(node)&&image_path_size+node.length<=2048);
		image_path_size+=node.length;
		if(node.type==DEVICE_PATH_TYPE_END&&node.sub_type==DEVICE_PATH_SUB_TYPE_END)break;
	}
	uintn_t size=0;
	REQUIRE(database->export_package_lists(database,handle,&size,NULL)==EFI_BUFFER_TOO_SMALL&&size==sizeof(list)+sizeof(uint32_t)+image_path_size);
	uint8_t buffer[2048];
	size=sizeof(buffer);
	REQUIRE(database->export_package_lists(database,handle,&size,(void*)buffer)==EFI_SUCCESS&&
		exported_values(buffer,size,PROBE_ORIGINAL,PROBE_SECOND));
	efi_handle driver=NULL;
	REQUIRE(database->get_package_list_handle(database,handle,&driver)==EFI_SUCCESS&&driver==image);
	efi_hii_handle handles[4];
	length=0;
	REQUIRE(database->list_package_lists(database,EFI_HII_PACKAGE_TYPE_GUID,&second_guid,&length,NULL)==EFI_BUFFER_TOO_SMALL&&length==sizeof(handle));
	REQUIRE(database->list_package_lists(database,EFI_HII_PACKAGE_TYPE_GUID,&second_guid,&length,handles)==EFI_SUCCESS&&handles[0]==handle);
	phase=L"selective GUID update and notification ordering";
	update.first.value=PROBE_UPDATED;
	unsigned removes=remove_calls,adds=add_calls;
	REQUIRE(database->update_package_list(database,handle,&update.header)==EFI_SUCCESS&&remove_calls==removes+1&&add_calls==adds+1&&!callback_failed);
	size=sizeof(buffer);
	REQUIRE(database->export_package_lists(database,handle,&size,(void*)buffer)==EFI_SUCCESS&&exported_values(buffer,size,PROBE_UPDATED,PROBE_SECOND));
	phase=L"export callback updates before final copy";
	export_update=true;
	size=sizeof(buffer);
	REQUIRE(database->export_package_lists(database,handle,&size,(void*)buffer)==EFI_SUCCESS&&!export_update&&
		exported_values(buffer,size,PROBE_EXPORT_UPDATE,PROBE_SECOND)&&!callback_failed);
	REQUIRE(export_calls>=6);
	phase=L"keyboard";
	REQUIRE(keyboard_test()==EFI_SUCCESS);
	phase=L"remove-before-delete and stale handles";
	removes=remove_calls;
	REQUIRE(database->remove_package_list(database,handle)==EFI_SUCCESS&&remove_calls==removes+2&&!callback_failed);
	REQUIRE(database->remove_package_list(database,handle)==EFI_NOT_FOUND);
	REQUIRE(database->get_package_list_handle(database,handle,&driver)==EFI_NOT_FOUND);
	size=0;
	REQUIRE(database->export_package_lists(database,handle,&size,NULL)==EFI_NOT_FOUND);
	REQUIRE(database->update_package_list(database,handle,&update.header)==EFI_NOT_FOUND);
	REQUIRE(database->unregister_package_notify(database,notify_handle)==EFI_SUCCESS);
	REQUIRE(database->unregister_package_notify(database,notify_handle)==EFI_NOT_FOUND);
	REQUIRE(device_path_test()==EFI_SUCCESS);
	phase=L"unknown package preservation and malformed lists";
	struct{
		efi_hii_package_list_header header;
		uint32_t package;
		uint32_t value;
		uint32_t end;
	}__attribute__((packed)) unknown={list.header,package_word(PROBE_PACKAGE_TYPE,8),PROBE_ORIGINAL,list.end};
	unknown.header.length=sizeof(unknown);
	REQUIRE(database->new_package_list(database,&unknown.header,NULL,&handle)==EFI_SUCCESS);
	size=sizeof(buffer);
	REQUIRE(database->export_package_lists(database,NULL,&size,(void*)buffer)==EFI_SUCCESS&&size==sizeof(unknown)&&equal(buffer,&unknown,size));
	REQUIRE(database->remove_package_list(database,handle)==EFI_SUCCESS);
	unknown.package=package_word(PROBE_PACKAGE_TYPE,UINT32_C(0xffffff));
	REQUIRE(database->new_package_list(database,&unknown.header,NULL,&handle)==EFI_INVALID_PARAMETER);
	REQUIRE(boot->free_pool(database)==EFI_INVALID_PARAMETER&&boot->free_pages((efi_address){.ptr=database},1)==EFI_NOT_FOUND);
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI HII database probe passed\r\n");
	return EFI_SUCCESS;
#endif
}
