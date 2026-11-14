/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../bcdedit.h"
#include<errno.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define LOADER_GUID "{11111111-2222-3333-4444-555555555555}"
#define RESUME_GUID "{33333333-4444-5555-6666-777777777777}"
#define MEMDIAG_GUID "{44444444-5555-6666-7777-888888888888}"
#define INHERIT_GUID "{55555555-6666-7777-8888-999999999999}"
#define DEVICE_GUID "{66666666-7777-8888-9999-aaaaaaaaaaaa}"
#define SECOND_GUID "{22222222-3333-4444-5555-666666666666}"
#define DISK_GUID "{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}"
#define PARTITION_GUID "{01234567-89ab-cdef-0123-456789abcdef}"

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("libbcdedit selftest: FAIL: %s\n",message);
}

static bcd_object*create_object(
	bcd_store*store,const char*key,uint32_t type,const char*description
){
	bcd_guid guid;
	if(!bcd_guid_parse(key,&guid))return NULL;
	return bcd_store_create_object(store,&guid,type,description);
}

static bool object_list_has(bcd_object**objects,bcd_object*object){
	if(!objects)return false;
	for(size_t index=0;objects[index];index++)
		if(objects[index]==object)return true;
	return false;
}

static void test_app_items(bcd_store*store){
	bcd_object*loader=bcd_store_object(store,LOADER_GUID);
	bcd_object*resume=create_object(store,RESUME_GUID,0x10200004,"Resume");
	bcd_object*memdiag=create_object(store,MEMDIAG_GUID,0x10200005,"Memory test");
	bcd_object*inherit=create_object(store,INHERIT_GUID,0x20200003,"Inherited loader");
	bcd_object*manager=bcd_store_boot_manager(store);
	bcd_object**items=bcd_store_app_items(store);
	bcd_object*device=create_object(store,DEVICE_GUID,0x30000000,"Device");
	check(bcd_object_is_app_item(loader),"an OS loader is an application item");
	check(bcd_object_is_app_item(resume),"a resume object is an application item");
	check(bcd_object_is_app_item(memdiag),"a memory diagnostic object is an application item");
	check(bcd_object_is_app_item(inherit),"an inherited application is an application item");
	check(manager&&!bcd_object_is_app_item(manager),
		"the boot manager is not an application item");
	check(device&&!bcd_object_is_app_item(device),"a device object is not an application item");
	check(items&&object_list_has(items,loader)&&object_list_has(items,resume)&&
		object_list_has(items,memdiag)&&object_list_has(items,inherit),
		"the application item list covers loader, resume, memory test and inheritance");
	check(items&&!object_list_has(items,manager)&&!object_list_has(items,device),
		"the application item list excludes manager and device objects");
	free(items);
}

static void test_library_values(bcd_store*store){
	bcd_object*inherit=bcd_store_object(store,INHERIT_GUID);
	bcd_object*manager=bcd_store_boot_manager(store);
	const char text[]=LOADER_GUID "\n" SECOND_GUID;
	char*stored;
	check(inherit&&bcd_object_set_guid_list_text(inherit,0x14000006,text)==0,
		"write an inherited object list from text");
	stored=bcd_object_element_by_type(inherit,0x14000006)?
		bcd_element_guid_list_text(bcd_object_element_by_type(inherit,0x14000006)):NULL;
	check(stored&&!strcmp(stored,text),"inherited object text round trips");
	free(stored);
	check(bcd_object_set_guid_list_text(inherit,0x14000006,"{invalid}")<0&&
		bcd_object_element_by_type(inherit,0x14000006),
		"invalid inherited object text is rejected before writing");
	check(manager&&!bcd_object_boolean(manager,0x26000020,false)&&
		bcd_object_set_boolean(manager,0x26000020,true)==0&&
		bcd_object_boolean(manager,0x26000020,false),
		"boot manager booleans read and write through the library");
}

static void test_devices(bcd_store*store){
	bcd_object*loader=bcd_store_object(store,LOADER_GUID);
	bcd_element*element=bcd_object_create_element(loader,0x21000001);
	bcd_device device={0},container={0},parsed={0};
	bcd_guid partition,disk,options;
	char*existing=NULL,*readback=NULL,*text=NULL;
	bcd_guid_parse(PARTITION_GUID,&partition);
	bcd_guid_parse(DISK_GUID,&disk);
	bcd_guid_parse(SECOND_GUID,&options);
	check(bcd_device_set_partition(&device,&partition,&disk)==0&&
		(text=bcd_device_text(&device))&&
		bcd_device_parse_text(text,&parsed)==0&&
		parsed.type==BCD_DEVICE_PARTITION&&
		bcd_guid_equal(&parsed.partition,&partition)&&
		bcd_guid_equal(&parsed.disk,&disk),
		"GPT disk and partition boot data round trip");
	free(text),bcd_device_clear(&device),bcd_device_clear(&parsed);
	check(bcd_device_set_mbr(&device,0x78563412,0x1122334455667788ULL)==0&&
		(text=bcd_device_text(&device))&&
		bcd_device_parse_text(text,&parsed)==0&&
		parsed.partition_style==1&&parsed.disk_signature==0x78563412&&
		parsed.partition_offset==0x1122334455667788ULL,
		"MBR disk and partition boot data round trip");
	free(text),bcd_device_clear(&device),bcd_device_clear(&parsed);
	bcd_device_set_partition(&container,&partition,&disk);
	check(bcd_device_set_ramdisk(&device,&options,&container,
		"\\sources\\boot.wim")==0&&(text=bcd_device_text(&device))&&
		bcd_device_parse_text(text,&parsed)==0&&
		(readback=bcd_device_path(&parsed))&&
		!strcmp(readback,"\\sources\\boot.wim")&&
		bcd_element_set_device_text(element,text)==0,
		"WIM boot data preserves its container and path");
	free(readback),readback=NULL,free(text),text=NULL;
	bcd_device_clear(&device),bcd_device_clear(&parsed);
	check(bcd_device_set_locate(&device,BCD_LOCAL_VIRTUAL_DISK)==0&&
		(text=bcd_device_text(&device))&&!strcmp(text,"locate=virtualdisk")&&
		bcd_element_set_device_text(element,text)==0,
		"VHD boot data uses a virtual disk locate device");
	free(text),text=NULL,bcd_device_clear(&device);
	check(bcd_element_set_device_text(element,"locate=ramdisk")==0,
		"prepare a ramdisk locate device");
	bcd_device*ramdisk=bcd_element_device(element);
	bcd_device_free(ramdisk);
	check(bcd_element_set_device_text(element,"locate=virtualdisk")==0,
		"change a locate device text");
	ramdisk=bcd_element_device(element);
	check(ramdisk&&ramdisk->type==BCD_DEVICE_LOCATE&&
		ramdisk->local_type==BCD_LOCAL_VIRTUAL_DISK,
		"changing a locate device updates its expressed local type");
	bcd_device_free(ramdisk);
	check(bcd_element_set_device_text(element,
		"partition=mbr:78563412:1122334455667788")==0,
		"prepare an MBR device with independent opaque bytes");
	check(bcd_element_set_device_text(element,"locate=virtualdisk")==0,
		"replace an MBR device with a virtual disk");
	ramdisk=bcd_element_device(element);
	check(ramdisk&&ramdisk->type==BCD_DEVICE_LOCATE&&
		ramdisk->local_type==BCD_LOCAL_VIRTUAL_DISK,
		"changing device type discards the old record layout");
	bcd_device_free(ramdisk);
	check(bcd_element_set_device_text(element,"ramdisk=[boot]invalid")<0,
		"invalid WIM boot data is rejected");
	bcd_device*stored=bcd_element_device(element);
	existing=stored?bcd_device_text(stored):NULL;
	check(existing&&!strcmp(existing,"locate=virtualdisk"),
		"rejected boot data leaves the existing device unchanged");
	free(existing),bcd_device_free(stored),bcd_device_clear(&container);
}

unsigned bcdedit_unit_selftest(const char*path){
	bcd_store*store;
	failures=0;
	if(!path||!(store=bcd_store_open(path,true)))
		return 1;
	test_app_items(store);
	test_library_values(store);
	test_devices(store);
	check(bcd_store_commit(store)==0,"commit library edits");
	bcd_store_close(store);
	if(failures)printf("libbcdedit selftest: %u failure(s)\n",failures);
	return failures;
}
