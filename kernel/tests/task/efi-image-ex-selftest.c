/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-image-ex-test"
#include"../../uefi/providers/hii/image-private.h"
#include<kernel/tests/selftest.h>
#include"../../../utils/efi-fixtures/image-ex-data.h"
#include"../../../utils/efi-fixtures/image-codec-data.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void geometry_test(void){
	inspected_image inspected={0};
	check(
		!image_inspect(image_alpha_png,sizeof(image_alpha_png),IMAGE_ENCODING_PNG,2,&inspected)&&
		inspected.width==2&&inspected.height==1&&inspected.channels==4&&inspected.depth==32,
		"PNG header-only inspection reports RGBA geometry without producing pixels"
	);
	check(
		!image_inspect(image_progressive_jpeg,sizeof(image_progressive_jpeg),IMAGE_ENCODING_JPEG,4,&inspected)&&
		inspected.width==2&&inspected.height==2&&inspected.progressive&&inspected.channels==3&&inspected.depth==24,
		"JPEG geometry recognizes progressive frame metadata independently of baseline decoding"
	);
	decoded_image pixels={0};
	check(
		image_decode(image_progressive_jpeg,sizeof(image_progressive_jpeg),IMAGE_ENCODING_JPEG,4,&pixels)==ENOTSUP&&!pixels.pixels,
		"unsupported progressive JPEG remains eligible for a standard external decoder"
	);
	inspected_image original=inspected;
	check(
		image_inspect(image_alpha_png,8,IMAGE_ENCODING_PNG,2,&inspected)==EINVAL&&!memcmp(&inspected,&original,sizeof(inspected)),
		"truncated geometry query preserves the caller's previous metadata"
	);
}

static void extent_test(void){
	efi_domain*domain=efi_domain_create(7,EFI_EXECUTION_EL0),*foreign=efi_domain_create(7,EFI_EXECUTION_EL0);
	if(!check(domain&&foreign,"create isolated Pool extent test domains"))goto done;
	uintn_t pool=0,owned=0,pages=0,other=0;
	check(!efi_domain_allocate_pool(domain,efi_bs_data,PAGE_SIZE+1,&pool),"allocate actual two-page Pool allocation");
	check(!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&owned),"allocate provider-owned memory separately");
	check(!efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,1,&pages),"allocate actual AllocatePages source");
	check(!efi_domain_allocate_pool(foreign,efi_bs_data,1,&other),"allocate foreign Pool memory");
	size_t size=0;
	check(!efi_domain_pool_extent(domain,pool,&size)&&size==2*PAGE_SIZE,"Pool extent query validates base and exact complete allocation");
	check(efi_domain_pool_extent(domain,pool+PAGE_SIZE,&size)==EFI_INVALID_PARAMETER,"interior Pool pages cannot claim original allocation ownership");
	check(
		efi_domain_pool_extent(domain,owned,&size)==EFI_INVALID_PARAMETER&&efi_domain_pool_extent(domain,pages,&size)==EFI_INVALID_PARAMETER,
		"Pool extent query rejects provider-owned and AllocatePages memory"
	);
	check(efi_domain_pool_extent(domain,other,&size)==EFI_INVALID_PARAMETER,"foreign Runtime Pool address cannot be accepted as decoder output");
	check(
		!efi_domain_free_pool(domain,pool)&&efi_domain_pool_extent(domain,pool,&size)==EFI_INVALID_PARAMETER,
		"released Pool tokens cannot be accepted as late decoder results"
	);
done:
	if(domain){
		(void)efi_domain_terminate(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_terminate(foreign);
		efi_domain_unref(foreign);
	}
}

static void release(void*data){
	efi_domain_unref(data);
}

static void native(bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create independent ImageEx and external decoder Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"publish all Ex and builtin decoder method interfaces"))goto done;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	char*argv[]={fault?"/efi/image-ex-fault.efi":"/efi/image-ex-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-image-ex",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load actual native resident decoder driver and Ex fixture"))goto done;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start ImageEx native fixture");
		user_task_discard(child);
	}else{
		int error=task_join(child,&code);
		if(fault)check(!error&&code!=0,"resident external decoder fault terminates its entire Runtime");
		else check(
			!error&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native Ex/decoder methods, alpha overlay, ordered callbacks, unload pinning and GOP continuation handoff pass"
		);
	}
	task_put(pin);
	if(fault){
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when after.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
			do{
				(void)efi_domain_query(domain,&after);
				if(after.state==EFI_DOMAIN_DEAD)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(
			after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions&&!domain->provider_calls,
			"fault unwind releases decoded Pools, copied compressed input, arguments, driver pins and every image mapping"
		);
	}else{
		(void)efi_domain_query(domain,&after);
		check(
			after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before)&&
			!domain->provider_calls&&!domain->loaded_images,
			"success/error/unregister/unload paths return all decoder Pool and guest image allocations"
		);
		efi_hii_database*state=efi_provider_state(domain,EFI_PROVIDER_HII_DATABASE);
		check(state&&!state->bytes&&state->image_views,"only intentional immutable pixel views survive completed Ex calls");
		check(!efi_domain_destroy(domain),"destroy ImageEx Runtime after all callbacks finish");
		(void)efi_domain_query(domain,&after);
		check(
			after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages&&!domain->regions,
			"normal decoder teardown reclaims complete physical Runtime memory"
		);
	}
done:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
}

static int image_ex_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/image-ex-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	geometry_test();
	extent_test();
	native(false);
	native(true);
	log_info("EFI ImageEx self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_image_ex,"efi-image-ex","Native ImageEx and resident decoder lifecycle",
	image_ex_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT
);
