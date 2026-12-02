/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-memory-attribute-test"
#include"../../uefi/providers/memory-attribute/memory-attribute-private.h"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/domain/memory-region.h"
#include<kernel/tests/selftest.h>
#include"../../../utils/efi-fixtures/el1-contract.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static efi_status set(efi_domain*domain,uintn_t address,size_t size,uint64_t attributes){
	return efi_domain_update_memory_attributes(domain,address,size,attributes,EFI_MEMORY_ATTRIBUTE_SET);
}

static efi_status clear(efi_domain*domain,uintn_t address,size_t size,uint64_t attributes){
	return efi_domain_update_memory_attributes(domain,address,size,attributes,EFI_MEMORY_ATTRIBUTE_CLEAR);
}

static bool attributes_are(efi_domain*domain,uintn_t address,size_t size,uint64_t expected){
	uint64_t attributes=UINT64_MAX;
	return !efi_domain_get_memory_attributes(domain,address,size,&attributes)&&attributes==expected;
}

static void permissions(efi_domain*domain,uintn_t address){
	uint64_t generation=domain->memory_generation,attributes=UINT64_MAX;
	check(attributes_are(domain,address+7,2*PAGE_SIZE-14,0),"Get accepts unaligned byte spans and returns real initial RWX permissions");
	check(!set(domain,address,4*PAGE_SIZE,0)&&domain->memory_generation==generation,"zero attribute masks preserve the memory generation");
	check(
		!set(domain,address+PAGE_SIZE,PAGE_SIZE,EFI_MEMORY_RO)&&domain->memory_generation!=generation,
		"a genuine protection change invalidates the previous domain memory generation"
	);
	generation=domain->memory_generation;
	check(attributes_are(domain,address+PAGE_SIZE,PAGE_SIZE,EFI_MEMORY_RO),"RO is enforced and does not imply NX");
	uint32_t maximum=0;
	check(
		!mm_get_pinned_protection(domain->physical_mm,address+PAGE_SIZE,PAGE_SIZE,&maximum)&&
		maximum==(VM_READ|VM_WRITE|VM_EXEC),"firmware readonly does not revoke ownership of the caller's private RAM"
	);
	check(
		!set(domain,address+PAGE_SIZE,PAGE_SIZE,EFI_MEMORY_RO)&&domain->memory_generation==generation,
		"repeated protection requests do not invalidate a stable memory generation"
	);
	check(
		efi_domain_get_memory_attributes(domain,address,2*PAGE_SIZE,&attributes)==EFI_NO_MAPPING&&attributes==UINT64_MAX,
		"mixed protection spans return NO_MAPPING without changing the caller's result"
	);
	check(!set(domain,address,3*PAGE_SIZE,EFI_MEMORY_XP),"set NX across several differently protected VMAs");
	check(
		attributes_are(domain,address,PAGE_SIZE,EFI_MEMORY_XP)&&attributes_are(domain,address+PAGE_SIZE,PAGE_SIZE,EFI_MEMORY_RO|EFI_MEMORY_XP),
		"mixed updates preserve each page's independent readonly permission"
	);
	efi_memory_descriptor map[16];
	size_t count=ARRAY_SIZE(map);
	uint64_t map_generation=0;
	bool found=false;
	if(!efi_domain_memory_snapshot(domain,map,&count,&map_generation))for(size_t i=0;i<count;i++)
		if(map[i].physical_start.uintn==address+PAGE_SIZE&&map[i].pages==1)
			found=map[i].type==efi_loader_code&&(map[i].attribute&(EFI_MEMORY_RO|EFI_MEMORY_XP))==(EFI_MEMORY_RO|EFI_MEMORY_XP);
	check(found,"inventory publishes the changed attributes while preserving AllocatePages memory type");
	check(
		!clear(domain,address,3*PAGE_SIZE,EFI_MEMORY_RO)&&attributes_are(domain,address,3*PAGE_SIZE,EFI_MEMORY_XP),
		"clearing RO preserves NX and coalesces uniform permission spans"
	);
	check(!clear(domain,address,3*PAGE_SIZE,EFI_MEMORY_XP)&&attributes_are(domain,address,4*PAGE_SIZE,0),"clear NX restores the original executable allocation");
	static const struct{
		uint64_t attributes;
		efi_status status;
	}cases[]={
		{0,EFI_SUCCESS},
		{EFI_MEMORY_RO,EFI_SUCCESS},
		{EFI_MEMORY_XP,EFI_SUCCESS},
		{EFI_MEMORY_RO|EFI_MEMORY_XP,EFI_SUCCESS},
		{EFI_MEMORY_RP,EFI_UNSUPPORTED},
		{EFI_MEMORY_RP|EFI_MEMORY_RO,EFI_UNSUPPORTED},
		{EFI_MEMORY_RP|EFI_MEMORY_XP,EFI_UNSUPPORTED},
		{EFI_MEMORY_RP|EFI_MEMORY_RO|EFI_MEMORY_XP,EFI_SUCCESS},
	};
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		check(!clear(domain,address,PAGE_SIZE,EFI_MEMORY_RP|EFI_MEMORY_RO|EFI_MEMORY_XP),"restore permissions before the next independent attribute combination");
		check(
			set(domain,address,PAGE_SIZE,cases[i].attributes)==cases[i].status,
			"all attribute bit combinations either apply faithfully or reject an unrepresentable result"
		);
		check(
			attributes_are(domain,address,PAGE_SIZE,cases[i].status==EFI_SUCCESS?cases[i].attributes:0),
			"unsupported access combinations leave the original rights unchanged"
		);
	}
	uint32_t value=0x12345678,copied=0;
	check(mm_copy_from_user(domain->mm,&copied,address,sizeof(copied))==EFAULT,"full read protection denies an actual guest copy");
	check(!clear(domain,address,PAGE_SIZE,EFI_MEMORY_RP|EFI_MEMORY_RO|EFI_MEMORY_XP),"restore a populated no-access allocation");
	check(
		!mm_copy_to_user(domain->mm,address,&value,sizeof(value))&&!mm_copy_from_user(domain->mm,&copied,address,sizeof(copied))&&copied==value,
		"the same physical allocation becomes writable again after restoring access"
	);
}

static void invalid_ranges(efi_domain*domain,uintn_t address,uintn_t foreign){
	uint64_t attributes=UINT64_MAX,generation=domain->memory_generation;
	check(efi_domain_get_memory_attributes(domain,address,0,&attributes)==EFI_INVALID_PARAMETER,"zero query lengths are invalid");
	check(efi_domain_get_memory_attributes(domain,address,PAGE_SIZE,NULL)==EFI_INVALID_PARAMETER,"NULL query outputs are invalid");
	check(set(domain,address,PAGE_SIZE,EFI_MEMORY_WB)==EFI_INVALID_PARAMETER,"cache policy changes are not accepted as access attributes");
	check(set(domain,address+1,PAGE_SIZE,EFI_MEMORY_RO)==EFI_UNSUPPORTED,"unaligned updates do not silently change adjacent bytes");
	check(efi_domain_get_memory_attributes(domain,UINT64_MAX-15,32,&attributes)==EFI_UNSUPPORTED,"wrapped physical ranges are unsupported");
	check(set(domain,foreign,PAGE_SIZE,EFI_MEMORY_RO)==EFI_ACCESS_DENIED,"another Runtime's physical pages cannot be changed");
	check(efi_domain_get_memory_attributes(domain,foreign,PAGE_SIZE,&attributes)==EFI_UNSUPPORTED,"another Runtime's physical permissions are not exposed");
	check(domain->memory_generation==generation,"all failed range checks preserve the memory generation");
}

static void source_tests(efi_domain*domain){
	uintn_t firmware=0,image=0,pool=0;
	efi_memory_region*region=NULL;
	if(check(!efi_domain_allocate_owned(domain,efi_bs_code,1,VM_READ|VM_EXEC,&firmware),"allocate actual firmware-owned executable backing")){
		check(attributes_are(domain,firmware,PAGE_SIZE,EFI_MEMORY_RO),"firmware-controlled memory is queryable with its real permissions");
		uint32_t maximum=0;
		check(
			!mm_get_pinned_protection(domain->physical_mm,firmware,PAGE_SIZE,&maximum)&&maximum==(VM_READ|VM_EXEC),
			"firmware-owned code retains an independent readonly maximum"
		);
		check(clear(domain,firmware,PAGE_SIZE,EFI_MEMORY_RO)==EFI_ACCESS_DENIED,"the protocol cannot make kernel-owned EFI stubs writable");
		check(!efi_domain_free_owned(domain,firmware,1),"private firmware ownership remains intact");
	}
	if(check(!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_WRITE,&firmware),"create a legacy write-only logical mapping")){
		uint64_t attributes=UINT64_MAX;
		check(
			efi_domain_get_memory_attributes(domain,firmware,PAGE_SIZE,&attributes)==EFI_UNSUPPORTED&&attributes==UINT64_MAX,
			"Get never reports enforced RP when the old mapping backend actually implies readable access"
		);
		check(!efi_domain_free_owned(domain,firmware,1),"release the legacy permission fixture through its original owner");
	}
	if(check(!efi_domain_allocate_region(domain,efi_rs_data,PAGE_SIZE,VM_READ|VM_WRITE,&region),"allocate a distinct firmware-owned Runtime region")){
		uintn_t base=mm_pinned_phys(region->memory);
		check(
			attributes_are(domain,base,PAGE_SIZE,EFI_MEMORY_XP)&&set(domain,base,PAGE_SIZE,EFI_MEMORY_RO)==EFI_ACCESS_DENIED,
			"adopted Runtime backing stays queryable and firmware-controlled"
		);
		check(!efi_domain_release_region(domain,region),"release the protected Runtime region without a leaked pin");
	}
	if(check(!efi_domain_allocate_image(domain,efi_loader_code,2,&image),"allocate explicit PE image ownership")){
		check(
			!set(domain,image,PAGE_SIZE,EFI_MEMORY_RO)&&attributes_are(domain,image,PAGE_SIZE,EFI_MEMORY_RO),
			"loaded image pages support explicit permission changes"
		);
		check(efi_domain_free_pages(domain,image,2)==EFI_NOT_FOUND,"attribute changes never convert image storage into an AllocatePages result");
		check(!efi_domain_free_owned(domain,image,2),"original image ownership still frees its complete extent");
	}
	if(check(!efi_domain_allocate_pool(domain,efi_loader_data,32,&pool),"allocate a pool object with actual page backing")){
		check(
			!set(domain,pool,PAGE_SIZE,EFI_MEMORY_RO)&&attributes_are(domain,pool,PAGE_SIZE,EFI_MEMORY_RO|EFI_MEMORY_XP),
			"pool access changes retain the allocation's original NX state"
		);
		check(!efi_domain_free_pool(domain,pool),"FreePool still accepts exactly the original pool object");
		check(set(domain,pool,PAGE_SIZE,EFI_MEMORY_RO)==EFI_ACCESS_DENIED,"freed conventional storage remains controlled by its allocator");
	}
}

static void core_tests(void){
	efi_domain*a=efi_domain_create(9,EFI_EXECUTION_EL0),*b=efi_domain_create(9,EFI_EXECUTION_EL0);
	uintn_t memory=0,foreign=0;
	if(check(a&&b,"create independent physical memory-attribute domains")){
		if(check(
			!efi_domain_allocate_pages(a,allocate_any_pages,efi_loader_code,4,&memory)&&
			!efi_domain_allocate_pages(b,allocate_any_pages,efi_loader_data,1,&foreign),"allocate genuinely separate user-owned physical pages"
		)){
			permissions(a,memory);
			invalid_ranges(a,memory,foreign);
			check(!efi_domain_free_pages(a,memory,4),"permission changes retain the original four-page allocation source and bounds");
		}
		source_tests(a);
	}
	if(a){
		mm_struct*ownership=mm_ref(a->physical_mm);
		check(!efi_domain_destroy(a),"destroy the primary attribute domain");
		efi_domain_info info;
		check(!efi_domain_query(a,&info)&&info.free_pages==info.pages,"attribute operations retain no extra physical allocation");
		check(ownership&&!ownership->areas,"Runtime destruction revokes maximum access even with an external ownership-MM reference");
		mm_unref(ownership);
		efi_domain_unref(a);
	}
	if(b){
		check(!efi_domain_destroy(b),"destroy the foreign attribute domain");
		efi_domain_unref(b);
	}
}

static void provider_tests(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a real memory-attribute provider Runtime"))return;
	uintn_t memory=0;
	if(check(
		!efi_execution_tables_create(domain)&&!efi_domain_allocate_pool(domain,efi_loader_data,PAGE_SIZE,&memory),
		"prepare real public interface and writable guest output"
	)){
		efi_memory_attribute_state*state=efi_provider_state(domain,EFI_PROVIDER_MEMORY_ATTRIBUTE);
		if(check(state!=NULL,"find the actual provider instance")){
			uint64_t args[8]={state->backing,state->stubs,PAGE_SIZE,memory};
			check(
				!efi_provider_invoke(domain,EFI_PROVIDER_MEMORY_ATTRIBUTE,EFI_MEMORY_ATTRIBUTE_GET,args),
				"Get reports actual firmware stub permissions through the provider dispatcher"
			);
			uint64_t attributes=0;
			(void)mm_copy_from_user(domain->mm,&attributes,memory,sizeof(attributes));
			check(attributes==EFI_MEMORY_RO,"provider output copies exactly the real access flags");
			args[0]=0;
			check(
				efi_provider_invoke(domain,EFI_PROVIDER_MEMORY_ATTRIBUTE,EFI_MEMORY_ATTRIBUTE_GET,args)==EFI_INVALID_PARAMETER,
				"NULL This cannot use an otherwise valid method"
			);
			args[0]=state->backing,args[3]=state->stubs;
			check(
				efi_provider_invoke(domain,EFI_PROVIDER_MEMORY_ATTRIBUTE,EFI_MEMORY_ATTRIBUTE_GET,args)==EFI_INVALID_PARAMETER,
				"Get cannot overwrite RX service stubs"
			);
		}
	}
	check(!efi_domain_destroy(domain),"destroy the actual provider Runtime");
	efi_domain_unref(domain);
}

static void release(void*data){
	efi_domain_unref(data);
}

static void native(const char*path,bool fault,bool foreign){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain!=NULL,"create isolated Runtime for real protection instructions"))return;
	efi_domain*peer=NULL;
	uintn_t address=0;
	uint64_t canary=UINT64_C(0x12345678fedcba98);
	if(foreign){
		peer=efi_domain_create(8,EFI_EXECUTION_EL0);
		uintn_t parameter=0,handle=0;
		const efi_guid guid=EFI_EL1_FOREIGN_GUID;
		bool prepared=peer&&!efi_domain_allocate_pages(peer,allocate_any_pages,efi_loader_data,1,&address)&&
			!efi_domain_allocate_owned(domain,efi_loader_data,1,VM_READ|VM_WRITE,&parameter);
		if(prepared){
			efi_el1_foreign info={address};
			prepared=!mm_copy_to_user(peer->mm,address,&canary,sizeof(canary))&&
				!mm_copy_to_user(domain->mm,parameter,&info,sizeof(info))&&
				!efi_protocol_install(domain,&handle,&guid,parameter,true);
		}
		if(!check(prepared,"prepare explicit foreign backing and a private test descriptor"))goto done;
	}
	log_debug("EFI memory attribute native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-attribute-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(check(child!=NULL,"load actual protection instruction fixture")){
		task*pin=task_get(child);
		if(task_start(child)){
			check(false,"start native protection fixture");
			user_task_discard(child);
		}else{
			int code=-1;
			bool joined=!task_join(child,&code);
			if(fault)check(joined&&code==128+SIGSEGV&&!pin->image_status_valid,"hardware rejects the forbidden RO, NX or RP access and terminates only its Runtime");
			else check(
				joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
				"actual generated code follows public protection updates and writable hooks"
			);
		}
		task_put(pin);
	}
done:
	if(peer){
		uint64_t actual=0;
		check(
			address&&!mm_copy_from_user(peer->mm,&actual,address,sizeof(actual))&&actual==canary,
			"private caller page tables cannot alter another Runtime's physical backing"
		);
		check(!efi_domain_destroy(peer),"destroy the foreign probe's ownership domain");
		efi_domain_unref(peer);
	}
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
	check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,"native success and fault paths reclaim all provider and allocation pages");
	efi_domain_unref(domain);
}

static int attribute_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/memory-attribute-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	core_tests();
	provider_tests();
	native("/efi/memory-attribute-probe.efi",false,false);
	native("/efi/memory-attribute-ro-fault.efi",true,false);
	native("/efi/memory-attribute-nx-fault.efi",true,false);
	native("/efi/memory-attribute-rp-fault.efi",true,false);
	native("/efi/memory-attribute-context.efi",false,false);
	native("/efi/memory-attribute-context-ro-fault.efi",true,false);
	native("/efi/memory-attribute-context-fw-fault.efi",true,false);
	native("/efi/memory-attribute-context-foreign-fault.efi",true,true);
	native("/efi/memory-attribute-image-ro-fault.efi",true,false);
	log_info("EFI memory attribute self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_memory_attribute,"efi-memory-attribute","physical access attributes, ownership and native enforcement",
	attribute_selftest,SELFTEST_ALLOW_ENODEV
);
