/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../bcdedit.h"
#include<errno.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

#define LOADER_GUID "{11111111-2222-3333-4444-555555555555}"
#define RESUME_GUID "{33333333-4444-5555-6666-777777777777}"
#define MEMDIAG_GUID "{44444444-5555-6666-7777-888888888888}"
#define INHERIT_GUID "{55555555-6666-7777-8888-999999999999}"
#define DEVICE_GUID "{66666666-7777-8888-9999-aaaaaaaaaaaa}"
#define SECOND_GUID "{22222222-3333-4444-5555-666666666666}"
#define DISK_GUID "{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}"
#define PARTITION_GUID "{01234567-89ab-cdef-0123-456789abcdef}"
#define INFO_BYTES 0x0bad0001U

static unsigned failures;
static char*expected_loader_description;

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
	bcd_guid ordered[2];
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
	check(bcd_guid_parse(LOADER_GUID,&ordered[0])&&
		bcd_guid_parse(SECOND_GUID,&ordered[1])&&
		(stored=bcd_guid_list_text(ordered,2))&&strlen(stored)==77&&
		stored[38]=='\n'&&!memchr(stored,0,77),
		"two GUIDs are separated by one newline without an embedded NUL");
	free(stored);
}

static void test_devices(bcd_store*store){
	bcd_object*loader=bcd_store_object(store,LOADER_GUID);
	bcd_element*element=bcd_object_create_element(loader,0x21000001);
	bcd_device device={0},container={0},parsed={0};
	bcd_guid partition,disk,options;
	char*existing=NULL,*readback=NULL,*text=NULL;
	char disk_text[40];
	bcd_guid_parse(PARTITION_GUID,&partition);
	bcd_guid_parse(DISK_GUID,&disk);
	bcd_guid_parse(SECOND_GUID,&options);
	check(bcd_device_set_partition(&device,&partition,&disk)==0&&
		(text=bcd_device_text(&device))&&
		bcd_device_parse_text(text,&parsed)==0&&
		parsed.type==BCD_DEVICE_PARTITION&&
		bcd_device_get_kind(&parsed)==BCD_DEVICE_KIND_GPT_PARTITION&&
		bcd_guid_equal(&parsed.partition,&partition)&&
		bcd_guid_equal(&parsed.disk,&disk),
		"GPT disk and partition boot data round trip");
	free(text),bcd_device_clear(&device),bcd_device_clear(&parsed);
	check(bcd_device_set_mbr(&device,0x78563412,0x1122334455667788ULL)==0&&
		(text=bcd_device_text(&device))&&
		bcd_device_parse_text(text,&parsed)==0&&
		bcd_device_get_kind(&parsed)==BCD_DEVICE_KIND_MBR_PARTITION&&
		parsed.partition_style==1&&parsed.disk_signature==0x78563412&&
		parsed.partition_offset==0x1122334455667788ULL,
		"MBR disk and partition boot data round trip");
	free(text),bcd_device_clear(&device),bcd_device_clear(&parsed);
	bcd_device_set_partition(&container,&partition,&disk);
	check(bcd_device_set_ramdisk(&device,&options,&container,
		"\\sources\\boot.wim")==0&&(text=bcd_device_text(&device))&&
		bcd_device_parse_text(text,&parsed)==0&&
		bcd_device_get_kind(&parsed)==BCD_DEVICE_KIND_WIM&&
		(readback=bcd_device_path(&parsed))&&
		!strcmp(readback,"\\sources\\boot.wim")&&
		bcd_element_set_device_text(element,text)==0,
		"WIM boot data preserves its container and path");
	free(readback),readback=NULL,free(text),text=NULL;
	bcd_device_clear(&device),bcd_device_clear(&parsed);
	check(bcd_device_set_vhd(&device,&container,"\\vhds\\system.vhdx")==0&&
		(text=bcd_device_text(&device))&&
		bcd_device_parse_text(text,&parsed)==0&&
		bcd_device_get_kind(&parsed)==BCD_DEVICE_KIND_VHD&&
		(readback=bcd_device_path(&parsed))&&
		!strcmp(readback,"\\vhds\\system.vhdx"),
		"VHD boot data preserves its container and path");
	free(readback),readback=NULL,free(text),text=NULL;
	bcd_device_clear(&device),bcd_device_clear(&parsed);
	check(bcd_device_set_disk_gpt(&device,&disk)==0&&
		(text=bcd_device_text(&device))&&
		bcd_guid_format(&disk,disk_text,sizeof(disk_text))&&
		!strcmp(text+5,disk_text)&&bcd_device_parse_text(text,&parsed)==0&&
		bcd_device_get_kind(&parsed)==BCD_DEVICE_KIND_GPT_DISK,
		"GPT whole-disk boot data round trips");
	free(text),text=NULL,bcd_device_clear(&device),bcd_device_clear(&parsed);
	check(bcd_device_set_disk_mbr(&device,0x78563412)==0&&
		(text=bcd_device_text(&device))&&
		!strcmp(text,"disk=mbr:78563412")&&
		bcd_device_parse_text(text,&parsed)==0&&
		bcd_device_get_kind(&parsed)==BCD_DEVICE_KIND_MBR_DISK,
		"MBR whole-disk boot data round trips");
	free(text),text=NULL,bcd_device_clear(&device),bcd_device_clear(&parsed);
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
	check(bcd_element_set_device_text(element,"vhd=[boot]relative.vhdx")<0&&
		bcd_element_set_device_text(element,"disk=not-a-guid")<0,
		"invalid VHD and disk boot data are rejected");
	{
		uint8_t invalid[BCD_DEVICE_SIZE]={0};
		invalid[0x10]=BCD_DEVICE_PARTITION;
		invalid[0x18]=0x48,invalid[0x34]=2;
		check(!bcd_device_parse(invalid,sizeof(invalid),&parsed),
			"an unknown partition style is rejected");
	}
	{
		uint8_t truncated[BCD_DEVICE_SIZE]={0};
		truncated[0x10]=BCD_DEVICE_DISK;
		truncated[0x18]=0x48;
		truncated[0x20]=BCD_LOCAL_RAMDISK;
		truncated[0x44]=BCD_DEVICE_PARTITION;
		check(!bcd_device_parse(truncated,sizeof(truncated),&parsed),
			"a truncated nested partition device is rejected");
	}
	bcd_device*stored=bcd_element_device(element);
	existing=stored?bcd_device_text(stored):NULL;
	check(existing&&!strcmp(existing,"locate=virtualdisk"),
		"rejected boot data leaves the existing device unchanged");
	free(existing),bcd_device_free(stored),bcd_device_clear(&container);
}

static void test_boot_info_write(bcd_store*store){
	static const uint8_t opaque[]={0x01,0x23,0x45,0x67,0x89};
	bcd_object*loader=bcd_store_object(store,LOADER_GUID);
	bcd_object*memdiag=bcd_store_object(store,MEMDIAG_GUID);
	bcd_object*manager=bcd_store_boot_manager(store);
	bcd_element*element;
	bcd_boot_info info={0},invalid={0};
	bcd_guid resume = { 0 };
	bcd_guid order[2], sequence[2], duplicate[2], default_object;
	check(loader&&memdiag&&bcd_guid_parse(RESUME_GUID,&resume)&&
		bcd_guid_parse(DISK_GUID,&default_object),
		"prepare objects for boot information");
	expected_loader_description=loader?bcd_object_description(loader):NULL;
	element=bcd_object_create_element(loader,INFO_BYTES);
	check(element&&bcd_element_set_binary(element,opaque,sizeof(opaque))==0,
		"store an unrelated element before boot information edits");
	invalid.locale="en_US";
	check(loader&&manager&&bcd_store_write_boot_info(store,&invalid)<0&&
		!bcd_object_element_by_type(manager,0x12000005),
		"the invalid locale is rejected without a write");
	order[0]=*bcd_object_guid(loader),order[1]=*bcd_object_guid(memdiag);
	sequence[0]=order[0],sequence[1]=order[1];
	duplicate[0]=order[0],duplicate[1]=order[0];
	info.description=strdup("Boot information");
	info.locale=strdup("de-DE");
	info.has_timeout=true,info.timeout=17;
	info.display_boot_menu=true,info.no_error_display=true;
	info.attempt_resume=true,info.process_custom_actions_first=true;
	info.persist_boot_sequence=true,info.disable_integrity_checks=true;
	info.display_advanced_options=true,info.display_options_edit=true;
	info.has_default_object=true,info.default_object=*bcd_object_guid(loader);
	info.has_resume_object=true,info.resume_object=resume;
	info.has_display_order=true,info.display_order=order;
	info.display_order_count=2;
	info.has_boot_sequence=true,info.boot_sequence=sequence;
	info.boot_sequence_count=2;
	info.has_tools_display_order=true,info.tools_display_order=&order[1];
	info.tools_display_order_count=1;
	invalid=info,invalid.boot_sequence=duplicate;
	check(bcd_store_write_boot_info(store,&invalid)<0,
		"duplicate object references are rejected before writing");
	{
		bcd_object*current=bcd_store_default_object(store);
		check(current&&!strcmp(bcd_object_key(current),SECOND_GUID),
			"a rejected boot information write leaves the default unchanged");
	}
	check(bcd_store_write_boot_info(store,&info)==0,
		"valid boot information is written");
	free(info.description),free(info.locale);
}

static void test_boot_info_read(bcd_store*store){
	static const uint8_t opaque[]={0x01,0x23,0x45,0x67,0x89};
	bcd_object*loader=bcd_store_object(store,LOADER_GUID);
	bcd_object*resume=bcd_store_object(store,RESUME_GUID);
	bcd_object*memdiag=bcd_store_object(store,MEMDIAG_GUID);
	bcd_element*element=loader?bcd_object_element_by_type(loader,INFO_BYTES):NULL;
	bcd_boot_info info={0};
	char*description=NULL;
	size_t length=0;
	void*data=element?bcd_element_data(element,&length):NULL;
	check(loader&&resume&&memdiag&&bcd_store_read_boot_info(store,&info)==0,
		"boot information reads back");
	check(info.description&&!strcmp(info.description,"Boot information")&&
		info.locale&&!strcmp(info.locale,"de-DE")&&info.has_timeout&&
		info.timeout==17&&info.display_boot_menu&&info.no_error_display&&
		info.attempt_resume&&info.process_custom_actions_first&&
		info.persist_boot_sequence&&info.disable_integrity_checks&&
		info.display_advanced_options&&info.display_options_edit,
		"boot information strings, timeout and switches round trip");
	check(info.has_default_object&&bcd_guid_equal(
		&info.default_object,bcd_object_guid(loader))&&
		info.has_resume_object&&bcd_guid_equal(
		&info.resume_object,bcd_object_guid(resume))&&
		info.has_display_order&&info.display_order_count==2&&
		bcd_guid_equal(&info.display_order[0],bcd_object_guid(loader))&&
		bcd_guid_equal(&info.display_order[1],bcd_object_guid(memdiag))&&
		info.has_boot_sequence&&info.boot_sequence_count==2&&
		bcd_guid_equal(&info.boot_sequence[1],bcd_object_guid(memdiag))&&
		info.has_tools_display_order&&info.tools_display_order_count==1,
		"boot information object references and ordered lists round trip");
	description=bcd_object_description(loader);
	check(data&&length==sizeof(opaque)&&!memcmp(data,opaque,sizeof(opaque)),
		"an unrelated element keeps every byte after boot information edits");
	check(expected_loader_description&&description&&
		!strcmp(description,expected_loader_description),
		"boot information edits leave the referenced object description alone");
	free(data),free(description),free(expected_loader_description);
	expected_loader_description=NULL,bcd_boot_info_clear(&info);
}

static void test_boot_info_empty_list(const char*path){
	bcd_store*store;
	bcd_object*manager;
	bcd_element*element;
	bcd_boot_info info={0};
	size_t length=0;
	void*data=NULL;
	check((store=bcd_store_open(path,true))!=NULL&&
		(manager=bcd_store_boot_manager(store))!=NULL&&
		bcd_object_set_guid_list(manager,0x24000001,NULL,0)==0&&
		bcd_store_commit(store)==0,
		"prepare an empty display order list");
	bcd_store_close(store);
	check((store=bcd_store_open(path,true))!=NULL&&
		bcd_store_read_boot_info(store,&info)==0&&
		info.has_display_order&&!info.display_order_count,
		"an empty display order reads as a present empty list");
	check(bcd_store_write_boot_info(store,&info)==0&&
		bcd_store_commit(store)==0,
		"an unchanged empty display order is written back");
	bcd_boot_info_clear(&info);
	bcd_store_close(store);
	check((store=bcd_store_open(path,false))!=NULL&&
		(manager=bcd_store_boot_manager(store))!=NULL&&
		(element=bcd_object_element_by_type(manager,0x24000001))!=NULL&&
		(data=bcd_element_data(element,&length))!=NULL&&length==2&&
		!((uint8_t*)data)[0]&&!((uint8_t*)data)[1],
		"an unchanged empty display order keeps its empty element");
	free(data),bcd_store_close(store);
}

static void test_commit_failure(bcd_store*store,const char*path){
	bcd_store*saved_store=NULL;
	bcd_object*object=bcd_store_object(store,LOADER_GUID),*saved_object;
	char backup[512],*original=NULL,*saved=NULL;
	bool moved=false,directory=false;
	int length=snprintf(backup,sizeof(backup),"%s.commit-test-backup",path);
	if(!object||length<0||(size_t)length>=sizeof(backup)||
	   !(original=bcd_object_description(object)))goto done;
	if(rename(path,backup)<0)goto done;
	moved=true;
	if(mkdir(path,0700)<0)goto done;
	directory=true;
	if(bcd_object_set_description(object,"uncommitted description")<0){
		check(false,"prepare an uncommitted BCD edit");
		goto done;
	}
	check(bcd_store_commit(store)<0,"a failed replacement reports an error");
	if((saved_store=bcd_store_open(backup,false))&&
	   (saved_object=bcd_store_object(saved_store,LOADER_GUID)))
		saved=bcd_object_description(saved_object);
	check(saved&&!strcmp(saved,original),
		"a failed BCD replacement preserves the previously committed file");
done:
	if(!directory)check(false,"prepare the failed replacement fixture");
	if(saved_store)bcd_store_close(saved_store);
	free(saved),free(original);
	if(directory)check(rmdir(path)==0,"remove the failed replacement fixture");
	if(moved)check(rename(backup,path)==0,"restore the committed BCD fixture");
}

unsigned bcdedit_unit_selftest(const char*path){
	bcd_store*store;
	failures=0;
	if(!path||!(store=bcd_store_open(path,true)))
		return 1;
	test_app_items(store);
	test_library_values(store);
	test_devices(store);
	test_boot_info_write(store);
	check(bcd_store_commit(store)==0,"commit library edits");
	test_commit_failure(store,path);
	bcd_store_close(store);
	if(!(store=bcd_store_open(path,false)))return failures+1;
	test_boot_info_read(store);
	bcd_store_close(store);
	test_boot_info_empty_list(path);
	if(failures)printf("libbcdedit selftest: %u failure(s)\n",failures);
	return failures;
}
