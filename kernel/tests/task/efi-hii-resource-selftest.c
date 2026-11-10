/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-hii-resource-test"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/providers/provider-private.h"
#include<efi/protocols/hii_package_list.h>
#include<kernel/tests/selftest.h>
#include"../../../utils/efi-fixtures/hii-contract.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void framing_test(void){
	uint8_t bytes[64]={0};
	efi_hii_package_list_header list={.guid=EFI_HII_FIXTURE_LIST_GUID,.length=48};
	uint32_t package=(EFI_HII_PACKAGE_TYPE_GUID<<EFI_HII_PACKAGE_TYPE_SHIFT)|24;
	uint32_t end=(EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT)|4;
	memcpy(bytes,&list,sizeof(list));
	memcpy(bytes+20,&package,sizeof(package));
	memcpy(bytes+44,&end,sizeof(end));
	size_t size=0;
	check(efi_hii_package_list_valid(bytes,sizeof(bytes),&size)&&size==48,"HII framing accepts complete GUID payload and final END package");
	check(!efi_hii_package_list_valid(NULL,sizeof(bytes),&size)&&!efi_hii_package_list_valid(bytes,sizeof(bytes),NULL),
		"HII validation rejects missing input/output");
	check(!efi_hii_package_list_valid(bytes,19,&size)&&!efi_hii_package_list_valid(bytes,47,&size),"header and declared list extents are bounded");
	uint32_t original=list.length;
	list.length=UINT32_MAX;
	memcpy(bytes,&list,sizeof(list));
	check(!efi_hii_package_list_valid(bytes,sizeof(bytes),&size),"oversized package list cannot expose adjacent image data");
	list.length=original;
	memcpy(bytes,&list,sizeof(list));
	uint32_t bad=EFI_HII_PACKAGE_TYPE_GUID<<EFI_HII_PACKAGE_TYPE_SHIFT;
	memcpy(bytes+20,&bad,sizeof(bad));
	check(!efi_hii_package_list_valid(bytes,sizeof(bytes),&size),"zero package length cannot loop");
	bad=(EFI_HII_PACKAGE_TYPE_GUID<<EFI_HII_PACKAGE_TYPE_SHIFT)|8;
	memcpy(bytes+20,&bad,sizeof(bad));
	check(!efi_hii_package_list_valid(bytes,sizeof(bytes),&size),"GUID package must include its complete GUID");
	bad=(EFI_HII_PACKAGE_TYPE_GUID<<EFI_HII_PACKAGE_TYPE_SHIFT)|60;
	memcpy(bytes+20,&bad,sizeof(bad));
	check(!efi_hii_package_list_valid(bytes,sizeof(bytes),&size),"individual package cannot escape the package list");
	memcpy(bytes+20,&package,sizeof(package));
	bad=(EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT)|8;
	memcpy(bytes+44,&bad,sizeof(bad));
	check(!efi_hii_package_list_valid(bytes,sizeof(bytes),&size),"END package must have header-only length");
	bad=(EFI_HII_PACKAGE_STRINGS<<EFI_HII_PACKAGE_TYPE_SHIFT)|4;
	memcpy(bytes+44,&bad,sizeof(bad));
	check(!efi_hii_package_list_valid(bytes,sizeof(bytes),&size),"package list must terminate with END");
	memcpy(bytes+20,&end,sizeof(end));
	check(!efi_hii_package_list_valid(bytes,sizeof(bytes),&size),"END cannot precede trailing declared packages");
	memcpy(bytes+20,&package,sizeof(package));
	memcpy(bytes+44,&end,sizeof(end));
	uint8_t misaligned[65];
	memcpy(misaligned+1,bytes,sizeof(bytes));
	check(efi_hii_package_list_valid(misaligned+1,sizeof(bytes),&size),"HII framing copies fields safely from unaligned resource payloads");
}

static void release(void*data){
	efi_domain_unref(data);
}

static void native_test(const char*path,bool resident){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create isolated HII resource Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"prepare service tables for actual resource images"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-hii-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load native HII application/driver fixture"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start native HII fixture");
		user_task_discard(child);
	}else check(!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"native HII payload, protocol notification and unload lifecycle pass");
	task_put(pin);
	if(resident){
		uintn_t interface=0;
		if(check(!efi_protocol_first(domain,&gEfiHiiPackageListProtocolGuid,&interface),"resident DXE retains its actual HII payload")){
			check(efi_provider_user_range(domain->mm,interface,EFI_HII_FIXTURE_LIST_LENGTH,VM_READ)&&
				!efi_provider_user_range(domain->mm,interface,EFI_HII_FIXTURE_LIST_LENGTH,VM_WRITE),
				"readonly PE resource section keeps user mapping permissions");
			uintn_t page=round_down(interface,PAGE_SIZE);
			check(efi_domain_free_pool(domain,interface)==EFI_INVALID_PARAMETER&&efi_domain_free_pages(domain,page,1)==EFI_NOT_FOUND,
				"guest frees cannot release image-owned HII backing");
		}
	}else{
		(void)efi_domain_query(domain,&after);
		check(
			!efi_protocol_count(domain,&gEfiHiiPackageListProtocolGuid)&&efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after),
			"App return and rejected HII images restore protocol count and exact pool allocation baseline");
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_info info={0};
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
		do{
			(void)efi_domain_query(domain,&info);
			if(info.state==EFI_DOMAIN_DEAD)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages&&!domain->regions,"destroy reclaims resource image and all related protocol/memory ownership");
	efi_domain_unref(domain);
}

static int hii_resource_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/hii-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	framing_test();
	native_test("/efi/hii-probe.efi",false);
	native_test("/efi/hii-app.efi",false);
	native_test("/efi/hii-driver.efi",true);
	log_info("EFI HII resource self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_hii_resource,"efi-hii-resource","Native PE HII resource publication and ownership",hii_resource_selftest,SELFTEST_ALLOW_ENODEV);
