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
#include"../../uefi/providers/provider-private.h"
#include"../../uefi/providers/device-path/device-path-private.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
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

static uintn_t device_path_invoke(efi_domain*domain,unsigned method,uint64_t*arguments){
	uintn_t result=0;
	check(efi_device_path_invoke_result(domain,method,arguments,&result)==EFI_SUCCESS,
		"native DevicePath result dispatcher reports success");
	return result;
}

static void malformed_utilities(efi_domain*domain,uintn_t path_page,uintn_t text_page,uintn_t meta_page){
	uint8_t*path=(void*)mm_phys_to_virt(path_page);
	uintn_t*meta=(void*)mm_phys_to_virt(meta_page);
	const uint8_t malformed[]={1,1,6,0,0,0,0x7f,1,4,0,1,1,2,0};
	memzero(path,PAGE_SIZE);
	memcpy(path,malformed,sizeof(malformed));
	const unsigned methods[]={0,1,2,3,4,5,6,9};
	for(size_t index=0;index<ARRAY_SIZE(methods);index++){
		uint64_t args[3]={path_page,0,0};
		if(methods[index]==5){meta[0]=path_page;meta[1]=123;args[0]=meta_page;args[1]=meta_page+sizeof(uintn_t);}
		uintn_t result=123;
		check(efi_device_path_call(domain,methods[index],args,&result)==EFI_INVALID_PARAMETER&&!result,
			"every full-path utility rejects an invalid node after a valid first instance");
		if(methods[index]==5)check(meta[0]==path_page&&meta[1]==123,"failed instance validation preserves both output arguments");
	}
	const uint8_t file_node[]={4,4,8,0,'a',0,'b',0};
	memcpy(path,file_node,sizeof(file_node));
	uint64_t args[3]={path_page,0,0};
	uintn_t result=123;
	check(efi_device_path_call(domain,8,args,&result)==EFI_INVALID_PARAMETER&&!result,
		"node text rejects an unterminated UTF-16 file node");
	args[0]=0,args[1]=path_page;
	check(efi_device_path_call(domain,3,args,&result)==EFI_INVALID_PARAMETER&&!result,
		"AppendDeviceNode rejects malformed single nodes without requiring a path terminator");
	args[0]=0x7f,args[1]=0xff,args[2]=8;
	check(efi_device_path_call(domain,7,args,&result)==EFI_INVALID_PARAMETER&&!result,
		"CreateDeviceNode rejects an oversized end node");
	char16*text=(void*)mm_phys_to_virt(text_page);
	const char16 broken[]=L"Pci(0,0),";
	memcpy(text,broken,sizeof(broken));
	args[0]=text_page;
	check(efi_device_path_call(domain,11,args,&result)==EFI_INVALID_PARAMETER&&!result,
		"text paths reject empty trailing instances");
	const char16 unknown[]=L"Unsupported(0)";
	memcpy(text,unknown,sizeof(unknown));
	check(efi_device_path_call(domain,10,args,&result)==EFI_UNSUPPORTED&&!result,
		"the bounded text grammar reports unsupported node names internally");
	check(efi_provider_invoke(domain,EFI_PROVIDER_DEVICE_PATH_UTILITIES,10,args)==EFI_UNSUPPORTED,
		"status-preserving dispatcher exposes the protocol status");
	args[0]=0;
	uintn_t status_result=123;
	check(efi_device_path_invoke_result(domain,10,args,&status_result)==EFI_INVALID_PARAMETER&&!status_result,
		"DevicePath result ABI preserves invalid input status and clears failed pointer outputs");
	check(efi_device_path_call(domain,12,args,&result)==EFI_UNSUPPORTED&&!result,
		"unknown internal method IDs use EFI_UNSUPPORTED");
}

static void result_failures(void){
	uint64_t args[]={0};
	uintn_t result=123;
	check(efi_device_path_invoke_result(NULL,0,args,&result)==EFI_INVALID_PARAMETER&&!result,
		"a missing domain clears the result before returning an error");
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a domain without prepared providers"))return;
	result=123;
	check(efi_device_path_invoke_result(domain,0,NULL,&result)==EFI_INVALID_PARAMETER&&!result,
		"a missing argument vector clears the result");
	check(efi_device_path_invoke_result(domain,0,args,NULL)==EFI_INVALID_PARAMETER,
		"a missing result is rejected without dereferencing it");
	result=123;
	check(efi_device_path_invoke_result(domain,0,args,&result)==EFI_UNSUPPORTED&&!result,
		"an unprepared provider clears the result");
#if defined(HAVE_cpu_context_aarch64)
	efi_execution*image=zalloc(sizeof(*image));
	cpu_context*context=zalloc(sizeof(*context));
	if(check(image&&context,"allocate the service failure context")){
		image->domain=domain;
		context->arm64.x9=EFI_PROVIDER_DEVICE_PATH_UTILITIES;
		context->arm64.x0=123;
		check(efi_provider_service(image,NULL,context)&&!context->arm64.x0,
			"the installed service returns zero for an unavailable DevicePath provider");
	}
#endif
	check(!efi_domain_destroy(domain),"destroy a domain after early result errors");
	result=123;
	check(efi_device_path_invoke_result(domain,0,args,&result)==EFI_ABORTED&&!result,
		"a dead domain clears the result and preserves its status");
#if defined(HAVE_cpu_context_aarch64)
	if(image&&context){
		context->arm64.x0=123;
		check(efi_provider_service(image,NULL,context)&&!context->arm64.x0,
			"the installed service returns zero after the domain dies");
	}
	free(context);
	free(image);
#endif
	efi_domain_unref(domain);
}

static void device_path_protocols(void){
	const efi_guid utilities_guid=EFI_DEVICE_PATH_UTILITIES_PROTOCOL_GUID;
	const efi_guid to_text_guid=EFI_DEVICE_PATH_TO_TEXT_PROTOCOL_GUID;
	const efi_guid from_text_guid=EFI_DEVICE_PATH_FROM_TEXT_PROTOCOL_GUID;
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0);
	int created=domain?efi_execution_tables_create(domain):EIO;
	uintn_t path_page=0,text_page=0,meta_page=0;
	check(domain&&created==0,"prepare device path Runtime");
	if(!domain||created)goto done;
	uintn_t utilities=0,to_text=0,from_text=0;
	uint64_t arguments[3]={0};
	uint8_t actual[64];
	const uint8_t expected_path[]={
		1,1,6,0,0x02,0x1f,
		1,1,6,0,0x00,0x00,
		0x7f,0xff,4,0
	};
	const char16 expected_text[]=L"Pci(0x1f,0x2)/Pci(0x0,0x0)";
	check(efi_protocol_first(domain,&utilities_guid,&utilities)==EFI_SUCCESS&&utilities,"publish DevicePathUtilities");
	check(efi_protocol_first(domain,&to_text_guid,&to_text)==EFI_SUCCESS&&to_text,"publish DevicePathToText");
	check(efi_protocol_first(domain,&from_text_guid,&from_text)==EFI_SUCCESS&&from_text,"publish DevicePathFromText");
	if(!check(
		!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&path_page)&&
		!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&text_page)&&
		!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&meta_page),
		"allocate device path argument pages"
	))goto done;
	uint8_t*path=(void*)mm_phys_to_virt(path_page);
	char16*text=(void*)mm_phys_to_virt(text_page);
	uintn_t*meta=(void*)mm_phys_to_virt(meta_page);
	memcpy(path,expected_path,sizeof(expected_path));
	arguments[0]=path_page;
	check(device_path_invoke(domain,0,arguments)==sizeof(expected_path),
		"DevicePathUtilities reports a complete path size");
	uintn_t duplicate=device_path_invoke(domain,1,arguments);
	check(duplicate&&!mm_copy_from_user(domain->mm,actual,duplicate,sizeof(expected_path))&&
		!memcmp(actual,expected_path,sizeof(expected_path)),"DevicePathUtilities duplicates a path");
	if(duplicate)efi_domain_free_pool(domain,duplicate);
	arguments[0]=path_page;
	arguments[1]=0;
	arguments[2]=0;
	uintn_t text_address=device_path_invoke(domain,9,arguments);
	check(text_address&&!mm_copy_from_user(domain->mm,actual,text_address,sizeof(expected_text))&&
		!memcmp(actual,expected_text,sizeof(expected_text)),"DevicePathToText emits a Pci path");
	if(text_address)efi_domain_free_pool(domain,text_address);
	memcpy(text,expected_text,sizeof(expected_text));
	arguments[0]=text_page;
	uintn_t rebuilt=device_path_invoke(domain,11,arguments);
	check(rebuilt&&!mm_copy_from_user(domain->mm,actual,rebuilt,sizeof(expected_path))&&
		!memcmp(actual,expected_path,sizeof(expected_path)),"DevicePathFromText parses a Pci path");
	if(rebuilt)efi_domain_free_pool(domain,rebuilt);
	const uint8_t multi_path[]={
		1,1,6,0,0x02,0x1f,
		0x7f,1,4,0,
		1,1,6,0,0x00,0x00,
		0x7f,0xff,4,0
	};
	memcpy(path,multi_path,sizeof(multi_path));
	meta[0]=path_page;
	meta[1]=~(uintn_t)0;
	arguments[0]=meta_page;
	arguments[1]=meta_page+sizeof(uintn_t);
	uintn_t instance=device_path_invoke(domain,5,arguments);
	const uint8_t first_instance[]={1,1,6,0,0x02,0x1f,0x7f,0xff,4,0};
	check(instance&&meta[1]==sizeof(first_instance)&&meta[0]==path_page+sizeof(first_instance)&&
		!mm_copy_from_user(domain->mm,actual,instance,sizeof(first_instance))&&
		!memcmp(actual,first_instance,sizeof(first_instance)),"DevicePathUtilities returns the first instance");
	if(instance)efi_domain_free_pool(domain,instance);
	instance=device_path_invoke(domain,5,arguments);
	const uint8_t second_instance[]={1,1,6,0,0x00,0x00,0x7f,0xff,4,0};
	check(instance&&meta[1]==sizeof(second_instance)&&meta[0]==0&&
		!mm_copy_from_user(domain->mm,actual,instance,sizeof(second_instance))&&
		!memcmp(actual,second_instance,sizeof(second_instance)),"DevicePathUtilities advances to the next instance");
	if(instance)efi_domain_free_pool(domain,instance);
	arguments[0]=path_page;
	check(device_path_invoke(domain,6,arguments)==true,
		"DevicePathUtilities detects a multi-instance path");
	memcpy(path,expected_path,sizeof(expected_path));
	check(device_path_invoke(domain,6,arguments)==false,
		"DevicePathUtilities accepts a single-instance path");
	arguments[0]=DEVICE_PATH_TYPE_HARDWARE_DEVICE;
	arguments[1]=1;
	arguments[2]=6;
	uintn_t node=device_path_invoke(domain,7,arguments);
	check(node&&!mm_copy_from_user(domain->mm,actual,node,6)&&actual[0]==1&&actual[1]==1&&
		actual[2]==6&&actual[3]==0&&!actual[4]&&!actual[5],"DevicePathUtilities creates a zeroed node");
	arguments[0]=0;
	arguments[1]=node;
	uintn_t appended=device_path_invoke(domain,3,arguments);
	const uint8_t node_path[]={1,1,6,0,0,0,0x7f,0xff,4,0};
	check(appended&&!mm_copy_from_user(domain->mm,actual,appended,sizeof(node_path))&&
		!memcmp(actual,node_path,sizeof(node_path)),"DevicePathUtilities appends a node to a null path");
	if(appended)efi_domain_free_pool(domain,appended);
	if(node)efi_domain_free_pool(domain,node);
	memcpy(path,expected_path,sizeof(expected_path));
	memcpy(path+sizeof(expected_path),expected_path,sizeof(expected_path));
	arguments[0]=path_page;
	arguments[1]=path_page+sizeof(expected_path);
	uintn_t combined=device_path_invoke(domain,4,arguments);
	check(combined&&!mm_copy_from_user(domain->mm,actual,combined,sizeof(expected_path)*2)&&
		!memcmp(actual,expected_path,12)&&actual[12]==0x7f&&actual[13]==1&&actual[14]==4&&
		!actual[15]&&!memcmp(actual+16,expected_path,sizeof(expected_path)),
		"DevicePathUtilities appends an instance without overwriting it");
	if(combined)efi_domain_free_pool(domain,combined);
	malformed_utilities(domain,path_page,text_page,meta_page);
done:
	if(path_page)efi_domain_free_owned(domain,path_page,1);
	if(text_page)efi_domain_free_owned(domain,text_page,1);
	if(meta_page)efi_domain_free_owned(domain,meta_page,1);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void installed_protocols(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/device-path-probe.efi",FILE_ROX))return;
	file_unref(f);
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create an installed DevicePath execution domain"))return;
	uint64_t args[]={0};
	check(!efi_execution_tables_create(domain)&&
		efi_provider_invoke(domain,EFI_PROVIDER_DEVICE_PATH_UTILITIES,12,args)==EFI_UNSUPPORTED,
		"native DevicePath dispatcher preserves an unsupported method status");
	check(efi_provider_invoke(domain,EFI_PROVIDER_CONSOLE,UINT_MAX,args)==EFI_UNSUPPORTED,
		"scalar-only providers retain their status ABI");
	char*argv[]={"/efi/device-path-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-device-path-probe",argv[0],argv,NULL,
		"efi-arm64",efi_domain_ref(domain),release_context);
	if(check(child!=NULL,"load the LocateProtocol DevicePath fixture")){
		task*pin=task_get(child);
		int code=-1;
		if(task_start(child)){
			check(false,"start the installed DevicePath fixture");
			user_task_discard(child);
		}else check(!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"installed DevicePath stubs return sizes, pointers, Booleans and failure NULL");
		task_put(pin);
	}
	check(!efi_domain_destroy(domain),"installed DevicePath calls release provider references");
	efi_domain_unref(domain);
}

static int efi_path_protocol_selftest(void){
	passed=failed=0;
	paths();
	protocols();
	result_failures();
	device_path_protocols();
	installed_protocols();
	log_info("EFI path protocol self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_path_protocol,"efi-path-protocol","EFI binary path and protocol registry self test",efi_path_protocol_selftest,SELFTEST_DEFAULT);
