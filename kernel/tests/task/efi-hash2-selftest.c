/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-hash2-test"
#include"../../uefi/providers/hash2/hash2-private.h"
#include"../../uefi/execution/execution-private.h"
#include<kernel/tests/selftest.h>
#include"../fixtures/hash-vectors.h"

static unsigned passed,failed;
static const efi_guid hash2_parent_alias_guid={0x8237a00d,1,2,{3}};
static const efi_guid hash2_stub_alias_guid={0x8237a00e,1,2,{3}};
static const efi_guid hash2_child_alias_guid={0x8237a011,1,2,{3}};

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static efi_status invoke(efi_domain*domain,efi_hash2_method method,uintn_t instance,uint64_t a,uint64_t b,uint64_t c,uint64_t d){
	uint64_t args[8]={instance,a,b,c,d};
	return efi_provider_invoke(domain,EFI_PROVIDER_HASH2,method,args);
}

static efi_status capture(uintn_t value,void*context){
	*(uintn_t*)context=value;
	return EFI_SUCCESS;
}

static void destroy_domain(efi_domain*domain){
	if(!domain)return;
	check(!efi_domain_destroy(domain),"destroy Hash2 Runtime with all child providers drained");
	efi_domain_info info;
	check(!efi_domain_query(domain,&info)&&info.free_pages==info.pages,"Hash2 children, interfaces and RX stubs return every owned physical page");
	selftest_wait_while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1)task_msleep(1);
	check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,"Hash2 teardown leaves no Runtime lifetime pin");
	efi_domain_unref(domain);
}

static void algorithm_tests(efi_domain*domain,uintn_t instance,uintn_t memory){
	static const efi_guid algorithms[]={
		EFI_HASH_ALGORITHM_MD5_GUID,EFI_HASH_ALGORITHM_SHA1_GUID,EFI_HASH_ALGORITHM_SHA224_GUID,
		EFI_HASH_ALGORITHM_SHA256_GUID,EFI_HASH_ALGORITHM_SHA384_GUID,EFI_HASH_ALGORITHM_SHA512_GUID,
	};
	uint8_t digest[66];
	for(unsigned i=0;i<ARRAY_SIZE(algorithms);i++){
		const hash_vector*vector=&hash_vectors[i];
		(void)mm_copy_to_user(domain->mm,memory,&algorithms[i],sizeof(efi_guid));
		uintn_t size=0;
		(void)mm_copy_to_user(domain->mm,memory+256,&size,sizeof(size));
		check(!invoke(domain,EFI_HASH2_GET_SIZE,instance,memory,memory+256,0,0),"GetHashSize accepts a standard algorithm GUID");
		(void)mm_copy_from_user(domain->mm,&size,memory+256,sizeof(size));
		check(size==vector->size,"GetHashSize returns the standard digest size");
		memset(digest,0xa5,sizeof(digest));
		(void)mm_copy_to_user(domain->mm,memory+127,digest,sizeof(digest));
		check(!invoke(domain,EFI_HASH2_HASH,instance,memory,memory+64,3,memory+128),"one-shot hashing succeeds for every advertised algorithm");
		(void)mm_copy_from_user(domain->mm,digest,memory+127,sizeof(digest));
		check(
			digest[0]==0xa5&&digest[vector->size+1]==0xa5&&hash_matches(digest+1,vector->abc,vector->size),
			"inline digest matches abc and preserves neighboring bytes"
		);
		check(!invoke(domain,EFI_HASH2_INIT,instance,memory,0,0,0),"initialize an independent stream");
		check(invoke(domain,EFI_HASH2_INIT,instance,memory,0,0,0)==EFI_ALREADY_STARTED,"HashInit cannot replace an unfinished operation");
		check(invoke(domain,EFI_HASH2_FINAL,instance,memory+128,0,0,0)==EFI_NOT_READY,"HashFinal requires at least one HashUpdate");
		check(
			!invoke(domain,EFI_HASH2_UPDATE,instance,memory+64,1,0,0)&&!invoke(domain,EFI_HASH2_UPDATE,instance,memory+65,2,0,0),
			"streaming accepts split message fragments"
		);
		check(!invoke(domain,EFI_HASH2_FINAL,instance,memory+128,0,0,0),"finalize a valid streaming digest");
		(void)mm_copy_from_user(domain->mm,digest,memory+128,vector->size);
		check(hash_matches(digest,vector->abc,vector->size),"streamed digest matches the independent known answer");
		check(invoke(domain,EFI_HASH2_FINAL,instance,memory+128,0,0,0)==EFI_NOT_READY,"HashFinal consumes its stream exactly once");
		check(
			!invoke(domain,EFI_HASH2_INIT,instance,memory,0,0,0)&&!invoke(domain,EFI_HASH2_UPDATE,instance,0,0,0,0)&&
			!invoke(domain,EFI_HASH2_FINAL,instance,memory+128,0,0,0),
			"zero-length Update counts toward the required streaming state transition"
		);
		(void)mm_copy_from_user(domain->mm,digest,memory+128,vector->size);
		check(hash_matches(digest,vector->empty,vector->size),"zero-length streams produce the standard empty digest");
	}
}

static void failure_tests(efi_domain*domain,uintn_t instance,uintn_t memory,uintn_t foreign,uintn_t readonly){
	(void)mm_copy_to_user(domain->mm,memory,&gEfiHashAlgorithmSha256Guid,sizeof(efi_guid));
	check(invoke(domain,EFI_HASH2_GET_SIZE,instance,0,memory+256,0,0)==EFI_UNSUPPORTED,"NULL algorithm is unsupported");
	check(invoke(domain,EFI_HASH2_GET_SIZE,instance,foreign,memory+256,0,0)==EFI_INVALID_PARAMETER,"foreign algorithm pointers are rejected");
	check(invoke(domain,EFI_HASH2_GET_SIZE,instance,memory,readonly,0,0)==EFI_INVALID_PARAMETER,"GetHashSize cannot overwrite executable stubs");
	check(invoke(domain,EFI_HASH2_GET_SIZE,instance,memory,0,0,0)==EFI_INVALID_PARAMETER,"GetHashSize rejects a NULL output");
	efi_guid unknown={0};
	(void)mm_copy_to_user(domain->mm,memory+32,&unknown,sizeof(unknown));
	check(invoke(domain,EFI_HASH2_GET_SIZE,instance,memory+32,memory+256,0,0)==EFI_UNSUPPORTED,"unknown algorithms are unsupported");
	unknown=(efi_guid){0x8628752a,0x6cb7,0x4814,{0x96,0xfc,0x24,0xa8,0x15,0xac,0x22,0x26}};
	(void)mm_copy_to_user(domain->mm,memory+32,&unknown,sizeof(unknown));
	check(invoke(domain,EFI_HASH2_INIT,instance,memory+32,0,0,0)==EFI_UNSUPPORTED,"legacy SHA256 NoPad GUID is not mislabeled as Hash2");
	check(invoke(domain,EFI_HASH2_UPDATE,instance,memory+64,3,0,0)==EFI_NOT_READY,"Update without Init is not ready");
	check(!invoke(domain,EFI_HASH2_INIT,instance,memory,0,0,0),"initialize before transactional failure checks");
	check(invoke(domain,EFI_HASH2_UPDATE,instance,foreign,3,0,0)==EFI_INVALID_PARAMETER,"Update cannot read another Runtime");
	check(invoke(domain,EFI_HASH2_UPDATE,instance,UINTN_MAX-1,8,0,0)==EFI_INVALID_PARAMETER,"wrapped message ranges fail before copying");
	check(invoke(domain,EFI_HASH2_HASH,instance,memory,memory+64,3,readonly)==EFI_INVALID_PARAMETER,"invalid one-shot output does not cancel the current stream");
	check(!invoke(domain,EFI_HASH2_UPDATE,instance,memory+64,3,0,0),"valid Update succeeds after rejected operations");
	check(invoke(domain,EFI_HASH2_FINAL,instance,readonly,0,0,0)==EFI_INVALID_PARAMETER,"Final cannot write RX stubs");
	check(invoke(domain,EFI_HASH2_FINAL,instance,foreign,0,0,0)==EFI_INVALID_PARAMETER,"Final cannot write another Runtime");
	check(!invoke(domain,EFI_HASH2_FINAL,instance,memory+128,0,0,0),"rejected Update and Final preserve the live operation");
	uint8_t digest[32];
	(void)mm_copy_from_user(domain->mm,digest,memory+128,sizeof(digest));
	check(hash_matches(digest,hash_vectors[3].abc,sizeof(digest)),"transactional failures leave the original message unchanged");
	check(
		!invoke(domain,EFI_HASH2_INIT,instance,memory,0,0,0)&&!invoke(domain,EFI_HASH2_HASH,instance,memory,0,0,memory+128)&&
		invoke(domain,EFI_HASH2_UPDATE,instance,memory+64,3,0,0)==EFI_NOT_READY,
		"a valid one-shot Hash cancels its instance's previous stream"
	);
	uint8_t message[1600];
	memset(message,'a',sizeof(message));
	(void)mm_copy_to_user(domain->mm,memory+512,message,sizeof(message));
	check(
		!invoke(domain,EFI_HASH2_HASH,instance,memory,memory+512,sizeof(message),memory+128),
		"one-shot messages span multiple bounded kernel transfer chunks"
	);
	(void)mm_copy_from_user(domain->mm,digest,memory+128,sizeof(digest));
	check(
		hash_matches(digest,"02bd176809d7b8345bc400174bf2003f5d9826b979d46359d7e873226f3e7038",sizeof(digest)),
		"chunked guest transfers produce the independent large-message digest"
	);
}

static bool provider_parent_alias_test(efi_domain*domain,efi_hash2_state*state,bool include_stub_alias){
	uintn_t alias=0,parent_handle=state->handle,backing=state->backing,stubs=state->stubs,observed=0;
	efi_protocol_binding pairs[]={
		{hash2_parent_alias_guid,backing},{hash2_stub_alias_guid,stubs},
	};
	size_t pair_count=include_stub_alias?ARRAY_SIZE(pairs):1;
	if(efi_protocol_install_many(domain,&alias,pairs,pair_count,true,false,NULL,NULL)!=EFI_SUCCESS)
		return false;
	efi_providers_clear(domain);
	efi_status parent=efi_protocol_remove_handle(domain,parent_handle);
	efi_status retained_backing=efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	efi_status retained_stubs=efi_domain_protect_owned(
		domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
	);
	bool alias_valid=efi_protocol_lookup(domain,alias,
		&hash2_parent_alias_guid,&observed)==EFI_SUCCESS&&observed==backing;
	(void)efi_protocol_uninstall_many(domain,alias,pairs,pair_count);
	(void)efi_protocol_remove_handle(domain,alias);
	parent=efi_protocol_remove_handle(domain,parent_handle);
	return parent==EFI_SUCCESS&&retained_backing==EFI_SUCCESS&&
		retained_stubs==EFI_SUCCESS&&alias_valid&&
		efi_domain_protect_owned(domain,backing,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_NOT_FOUND&&
		efi_domain_protect_owned(domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC)==EFI_NOT_FOUND;
}

static bool provider_child_alias_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	efi_hash2_state*state=NULL;
	uintn_t token=0,child_handle=0,child_backing=0,stubs=0,alias=0,interface=0;
	bool result=false;
	if(!domain||efi_execution_tables_create(domain))goto done;
	state=efi_provider_state(domain,EFI_PROVIDER_HASH2);
	if(!state||!state->handle||!state->stubs||efi_domain_allocate_owned(
		domain,efi_bs_data,1,VM_READ|VM_WRITE,&token
	)!=EFI_SUCCESS)goto done;
	memzero((void*)mm_phys_to_virt(token),sizeof(uintn_t));
	if(efi_hash2_create_child(domain,state,token)!=EFI_SUCCESS||
		mm_copy_from_user(
			domain->mm,&child_handle,token,sizeof(child_handle)
		))goto done;
	for(list*l=list_first(state->children);l;l=list_next(l)){
		container_val(child,l,efi_hash2_child,node);
		if(child->handle==child_handle)child_backing=child->backing;
	}
	stubs=state->stubs;
	if(!child_handle||!child_backing||!stubs||efi_protocol_install(
		domain,&alias,&hash2_child_alias_guid,child_backing,true
	)!=EFI_SUCCESS)goto done;
	efi_providers_clear(domain);
	efi_hash2_protocol protocol={0};
	bool retained=efi_domain_protect_owned(
		domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
	)==EFI_SUCCESS;
	bool alias_live=efi_protocol_lookup(
		domain,alias,&hash2_child_alias_guid,&interface
	)==EFI_SUCCESS&&interface==child_backing;
	bool backing_retained=efi_domain_protect_owned(
		domain,child_backing,1,efi_bs_data,VM_READ|VM_WRITE
	)==EFI_SUCCESS;
	if(alias_live)memcpy(
		&protocol,(void*)mm_phys_to_virt(interface),sizeof(protocol)
	);
	bool methods_live=alias_live&&protocol.get_hash_size==(
		(efi_hash2_get_size)(stubs+EFI_HASH2_GET_SIZE*EFI_PROVIDER_STUB_SIZE)
	);
	(void)efi_protocol_remove_handle(domain,alias);
	alias=0;
	(void)efi_protocol_remove_handle(domain,child_handle);
	result=retained&&backing_retained&&methods_live&&
		efi_domain_protect_owned(
			domain,child_backing,1,efi_bs_data,VM_READ|VM_WRITE
		)==EFI_NOT_FOUND&&efi_domain_protect_owned(
			domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
		)==EFI_NOT_FOUND;
	if(!result)log_error(
		"Hash2 child teardown retained=%u backing=%u alias=%u methods=%u",
		retained,backing_retained,alias_live,methods_live
	);
done:
	if(alias)efi_protocol_remove_handle(domain,alias);
	if(child_handle)efi_protocol_remove_handle(domain,child_handle);
	if(token)(void)efi_domain_free_owned(domain,token,1);
	if(domain){
		if(!efi_domain_destroy(domain)){
			selftest_wait_while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1)
				task_msleep(1);
		}
		efi_domain_unref(domain);
	}
	return result;
}

static void protocol_tests(void){
	efi_domain*a=efi_domain_create(10,EFI_EXECUTION_EL0),*b=efi_domain_create(9,EFI_EXECUTION_EL0),
		*c=efi_domain_create(10,EFI_EXECUTION_EL0);
	uintn_t memory=0,foreign=0;
	if(!check(a&&b&&c,"create independent Hash2 Runtime address spaces"))goto done;
	if(!check(!efi_execution_tables_create(a)&&!efi_execution_tables_create(b)&&
		!efi_execution_tables_create(c),"create actual Hash2 service binding providers"))goto done;
	const efi_guid hash_binding={0x42881c98,0xa4f3,0x44b0,{0xa3,0x9d,0xdf,0xa1,0x86,0x67,0xd8,0xcd}};
	uintn_t hash_interface=0;
	check(efi_protocol_first(a,&hash_binding,&hash_interface)==EFI_SUCCESS&&hash_interface,
		"Runtime publishes the Hash v1 service binding");
	efi_hash2_state*state=efi_provider_state(a,EFI_PROVIDER_HASH2),*other=efi_provider_state(b,EFI_PROVIDER_HASH2);
	if(!check(state&&other&&state->backing!=other->backing,"each Runtime exposes its own writable service binding"))goto done;
	if(!check(
		!efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&memory)&&
		!efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&foreign),"allocate actual guest message and handle buffers"
	))goto done;
	(void)mm_copy_to_user(a->mm,memory+64,"abc",3);
	uintn_t handle=0,instance=0;
	(void)mm_copy_to_user(a->mm,memory+256,&handle,sizeof(handle));
	check(invoke(a,EFI_HASH2_CREATE_CHILD,other->backing,memory+256,0,0,0)==EFI_INVALID_PARAMETER,"foreign service-binding This is rejected");
	check(invoke(a,EFI_HASH2_CREATE_CHILD,state->backing,foreign,0,0,0)==EFI_INVALID_PARAMETER,"CreateChild cannot change a foreign handle pointer");
	check(invoke(a,EFI_HASH2_CREATE_CHILD,state->backing,state->stubs,0,0,0)==EFI_INVALID_PARAMETER,"CreateChild cannot overwrite RX stubs");
	check(invoke(a, EFI_HASH2_DESTROY_CHILD, state->backing, other->handle, 0, 0, 0) ==
		EFI_INVALID_PARAMETER, "DestroyChild rejects a foreign Runtime handle");
	check(invoke(a, EFI_HASH2_DESTROY_CHILD, state->backing, state->handle, 0, 0, 0) ==
		EFI_UNSUPPORTED, "DestroyChild rejects a valid unrelated handle as unsupported");
	if(!check(!invoke(a,EFI_HASH2_CREATE_CHILD,state->backing,memory+256,0,0,0),"create a child through the actual provider dispatcher"))goto done;
	(void)mm_copy_from_user(a->mm,&handle,memory+256,sizeof(handle));
	if(!check(!efi_protocol_lookup(a,handle,&gEfiHash2ProtocolGuid,&instance)&&instance,"lookup the child's standard Hash2 interface"))goto done;
	check(invoke(b,EFI_HASH2_INIT,instance,foreign,0,0,0)==EFI_INVALID_PARAMETER,"a Hash2 instance cannot cross Runtime boundaries");
	algorithm_tests(a,instance,memory);
	failure_tests(a,instance,memory,foreign,state->stubs);
	uintn_t interface=0;
	check(
		!efi_protocol_open(a,handle,&gEfiHash2ProtocolGuid,state->handle,handle,EFI_OPEN_PROTOCOL_BY_DRIVER,capture,&interface),
		"a real driver consumer pins the Hash2 child interface"
	);
	check(invoke(a,EFI_HASH2_DESTROY_CHILD,state->backing,handle,0,0,0)==EFI_ACCESS_DENIED,"DestroyChild preserves an actively managed interface");
	check(!efi_protocol_close(a,handle,&gEfiHash2ProtocolGuid,state->handle,handle),"close the child consumer");
	check(!invoke(a,EFI_HASH2_DESTROY_CHILD,state->backing,handle,0,0,0),"DestroyChild removes its owned child");
	check(invoke(a,EFI_HASH2_INIT,instance,memory,0,0,0)==EFI_INVALID_PARAMETER,"stale child This cannot invoke freed state");
	check(invoke(a, EFI_HASH2_DESTROY_CHILD, state->backing, handle, 0, 0, 0) ==
		EFI_INVALID_PARAMETER, "destroying a removed child rejects a stale handle");
	check(invoke(a,EFI_HASH2_DESTROY_CHILD,state->backing,0,0,0,0)==EFI_INVALID_PARAMETER,"NULL child handles are invalid");
	/* Leave a child with a live stream for the Runtime teardown test. */
	handle=0;
	(void)mm_copy_to_user(a->mm,memory+256,&handle,sizeof(handle));
	check(!invoke(a,EFI_HASH2_CREATE_CHILD,state->backing,memory+256,0,0,0),"create a child intentionally owned by Runtime teardown");
	(void)mm_copy_from_user(a->mm,&handle,memory+256,sizeof(handle));
	if(!efi_protocol_lookup(a,handle,&gEfiHash2ProtocolGuid,&instance))
		check(!invoke(a,EFI_HASH2_INIT,instance,memory,0,0,0),"teardown also owns an unfinished incremental digest");
	check(provider_parent_alias_test(a,state,false),
		"Hash2 teardown retains stubs while a parent alias exists");
	check(provider_child_alias_test(),
		"Hash2 provider teardown retains stubs while a child alias exists");
	state=efi_provider_state(c,EFI_PROVIDER_HASH2);
	check(state&&provider_parent_alias_test(c,state,true),
		"Hash2 teardown retains parent backing and stubs while aliases exist");
done:
	destroy_domain(c);
	destroy_domain(b);
	destroy_domain(a);
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void native_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain!=NULL,"create an actual EFI Hash2 execution domain"))return;
	log_debug("EFI Hash2 native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	char*argv[]={"/efi/hash2-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-hash2-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	if(check(child!=NULL,"prepare native Hash2 and service-binding fixture")){
		task*pin=task_get(child);
		int code=-1;
		if(task_start(child)){
			check(false,"start native Hash2 fixture");
			user_task_discard(child);
		}else check(
			!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"actual EFI code executes six algorithms, streaming, independent children and writable method hooks"
		);
		task_put(pin);
	}
	destroy_domain(domain);
}

static int hash2_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/hash2-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	protocol_tests();
	native_test();
	log_info("EFI Hash2 self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_hash2,"efi-hash2","standard Hash2, child lifetime, isolation and native ABI",hash2_selftest,SELFTEST_ALLOW_ENODEV);
