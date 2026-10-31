/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-path-protocol-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/firmware/efi-path.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/mm/vma.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<efi/protocols/device_path_utils.h>
#include<efi/protocols/device_path_to_text.h>
#include<efi/protocols/device_path_from_text.h>
#include"../../uefi/execution/execution-private.h"

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void paths(void){
	char16 text[32];
	size_t units=0,size=0;
	void*path=NULL;
	bool multiple=false;
	check(
		!efi_utf8_to_utf16("a\xF0\x9F\x98\x80",text,ARRAY_SIZE(text),&units)&&units==3&&text[1]==0xD83D&&text[2]==0xDE00,
		"convert supplementary Unicode to UTF-16 surrogate pairs"
	);
	check(efi_utf8_to_utf16("\xC0\x80",text,ARRAY_SIZE(text),&units)==EILSEQ,"reject overlong UTF-8 sequences");
	check(efi_utf8_to_utf16("\xED\xA0\x80",text,ARRAY_SIZE(text),&units)==EILSEQ,"reject UTF-8 surrogate code points");
	check(efi_utf8_to_utf16("hello",text,2,&units)==ENOSPC,"bound UTF-16 output capacity");
	check(!efi_path_file("/EFI/\xE5\x90\x8D.efi",0x40000000,4096,&path,&size),"construct a physical image DevicePath with a Unicode file node");
	if(path){
		size_t validated=0;
		check(!efi_path_validate(path,size,&validated,&multiple)&&validated==size&&!multiple,"validate the complete generated DevicePath");
		check(efi_path_validate(path,size-1,&validated,&multiple)==EINVAL,"reject a truncated end node");
		efi_device_path_protocol*first=path;
		uint16_t length=first->length;
		first->length=0;
		check(efi_path_validate(path,size,&validated,&multiple)==EINVAL,"reject zero-length nodes without looping");
		first->length=length;
		free(path);
	}
	uint8_t multi[]={1,0xEE,4,0,0x7F,1,4,0,2,0xFE,4,0,0x7F,0xFF,4,0};
	check(!efi_path_validate(multi,sizeof(multi),&size,&multiple)&&multiple&&size==sizeof(multi),"preserve opaque nodes and validate multiple path instances");
	uint8_t invalid[]={0x7F,1,4,0,0x7F,0xFF,4,0};
	check(efi_path_validate(invalid,sizeof(invalid),&size,&multiple)==EINVAL,"reject an empty intermediate path instance");
	char*argv[]={"app","one","two words","\xE5\x90\x8D\xE7\xA7\xB0","",NULL};
	char16*options=NULL;
	check(!efi_load_options(argv,&options,&size),"build UTF-16 LoadOptions from command arguments");
	if(options){
		const char16 expected[]=L"one \"two words\" \u540d\u79f0 \"\"";
		check(size==sizeof(expected)&&!memcmp(options,expected,sizeof(expected)),"retain quoted spaces, Unicode and empty argument boundaries");
		free(options);
	}
}

static void protocols(void){
	efi_domain*a=efi_domain_create(6,EFI_EXECUTION_EL0),*b=efi_domain_create(6,EFI_EXECUTION_EL0);
	const efi_guid one={1,2,3,{4}},two={2,3,4,{5}};
	uintn_t first=0,second=0,handle=0,found=0,handles[8];
	check(a&&b,"create isolated protocol registries");
	if(!a||!b)goto done;
	efi_domain_info left={0},right={0};
	check(!efi_domain_query(a,&left)&&!efi_domain_query(b,&right),"query independent Runtime registry identities");
	efi_domain*page[1];
	uint64_t next=0;
	size_t count=efi_domain_list_get(page,1,left.id-1,&next);
	check(count==1&&page[0]==a&&next==left.id,"page Runtime enumeration without silently truncating entries");
	if(count)efi_domain_unref(page[0]);
	count=efi_domain_list_get(page,1,next,&next);
	check(count==1&&page[0]==b,"resume Runtime enumeration from its monotonic cursor");
	if(count)efi_domain_unref(page[0]);
	check(
		efi_domain_allocate_pool(a,efi_bs_data,32,&first)==EFI_SUCCESS&&efi_domain_allocate_pool(a,efi_bs_data,32,&second)==EFI_SUCCESS,
		"allocate valid guest interface objects"
	);
	check(efi_protocol_install(a,&handle,&one,first,true)==EFI_SUCCESS&&handle,"install a protocol on a kernel-issued handle");
	check(efi_domain_free_pages(a,handle,1)==EFI_NOT_FOUND,"protocol handle storage is object-owned rather than AllocatePages storage");
	check(efi_protocol_lookup(a,handle,&one,&found)==EFI_SUCCESS&&found==first,"query the registered interface by handle and GUID");
	check(efi_protocol_lookup(b,handle,&one,&found)==EFI_INVALID_PARAMETER,"another Runtime cannot resolve a foreign handle");
	uintn_t foreign=0;
	check(efi_protocol_install(b,&foreign,&one,first,true)==EFI_INVALID_PARAMETER,"reject a foreign Runtime's interface address");
	check(efi_protocol_install(a,&handle,&one,second,true)==EFI_INVALID_PARAMETER,"reject duplicate GUID installation on one handle");
	check(efi_protocol_install(a,&handle,&two,0,true)==EFI_SUCCESS,"allow marker protocols with null interfaces");
	check(efi_protocol_lookup(a,handle,&two,&found)==EFI_SUCCESS&&found==0,"distinguish a present marker protocol from a missing interface");
	check(efi_protocol_handles(a,NULL,handles,ARRAY_SIZE(handles))==1&&handles[0]==handle,"enumerate each handle once regardless of protocol count");
	check(efi_protocol_modify(a,handle,&one,second,first,false)==EFI_NOT_FOUND,"reinstall validates the old interface identity");
	check(efi_protocol_modify(a,handle,&one,first,second,false)==EFI_SUCCESS,"replace an installed interface atomically");
	check(efi_protocol_lookup(a,handle,&one,&found)==EFI_SUCCESS&&found==second,"queries observe the replaced interface");
	check(efi_protocol_modify(a,handle,&one,second,0,true)==EFI_SUCCESS,"uninstall an exact interface");
	check(efi_protocol_lookup(a,handle,&two,&found)==EFI_SUCCESS,"another protocol retains the handle lifetime");
	check(efi_protocol_modify(a,handle,&two,0,0,true)==EFI_SUCCESS,"release the final protocol and its owned handle");
	check(efi_protocol_lookup(a,handle,&one,&found)==EFI_INVALID_PARAMETER,"released handles no longer resolve");
	check(
		efi_domain_free_pool(a,first)==EFI_SUCCESS&&efi_domain_free_pool(a,second)==EFI_SUCCESS,
		"caller interface buffers retain their standard Pool ownership"
	);
done:
	if(a){
		(void)efi_domain_destroy(a);
		efi_domain_unref(a);
	}
	if(b){
		(void)efi_domain_destroy(b);
		efi_domain_unref(b);
	}
}

static void device_path_protocols(void){
	const efi_guid utilities_guid=EFI_DEVICE_PATH_UTILITIES_PROTOCOL_GUID;
	const efi_guid to_text_guid=EFI_DEVICE_PATH_TO_TEXT_PROTOCOL_GUID;
	const efi_guid from_text_guid=EFI_DEVICE_PATH_FROM_TEXT_PROTOCOL_GUID;
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0);
	int created=domain?efi_execution_tables_create(domain):EIO;
	check(domain&&created==0,"prepare device path Runtime");
	if(!domain||created)goto done;
	uintn_t utilities=0,to_text=0,from_text=0;
	check(efi_protocol_first(domain,&utilities_guid,&utilities)==EFI_SUCCESS&&utilities,"publish DevicePathUtilities");
	check(efi_protocol_first(domain,&to_text_guid,&to_text)==EFI_SUCCESS&&to_text,"publish DevicePathToText");
	check(efi_protocol_first(domain,&from_text_guid,&from_text)==EFI_SUCCESS&&from_text,"publish DevicePathFromText");
done:
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

static int efi_path_protocol_selftest(void){
	passed=failed=0;
	paths();
	protocols();
	device_path_protocols();
	log_info("EFI path protocol self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_path_protocol,"efi-path-protocol","EFI binary path and protocol registry self test",efi_path_protocol_selftest,SELFTEST_DEFAULT);
