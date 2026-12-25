/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-dxe-test"
#include"../../uefi/providers/dxe/dxe-private.h"
#if defined(__aarch64__)
#include"../../uefi/execution/arm64/cpu-state-private.h"
#endif
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/firmware/efi-variable.h>

extern const efi_guid gEfiGlobalVariableGuid;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static efi_status reject_attributes(void*context,uint64_t base,uint64_t length,uint64_t attributes){
	unsigned*calls=context;
	(void)base;
	(void)length;
	(void)attributes;
	(*calls)++;
	return EFI_ACCESS_DENIED;
}

static void services_model(void){
	static const struct{
		unsigned method,arguments;
		bool needs_core;
	}expected[]={
		{EFI_DXE_ADD_MEMORY,4,true},
		{EFI_DXE_ALLOCATE_MEMORY,7,true},
		{EFI_DXE_FREE_MEMORY,2,true},
		{EFI_DXE_REMOVE_MEMORY,2,true},
		{EFI_DXE_GET_MEMORY_DESCRIPTOR,2,true},
		{EFI_DXE_SET_MEMORY_ATTRIBUTES,3,true},
		{EFI_DXE_GET_MEMORY_MAP,2,true},
		{EFI_DXE_ADD_IO,3,true},
		{EFI_DXE_ALLOCATE_IO,7,true},
		{EFI_DXE_FREE_IO,2,true},
		{EFI_DXE_REMOVE_IO,2,true},
		{EFI_DXE_GET_IO_DESCRIPTOR,2,true},
		{EFI_DXE_GET_IO_MAP,2,true},
		{EFI_DXE_DISPATCH,EFI_PROVIDER_NO_ARGUMENTS,true},
		{EFI_DXE_SCHEDULE,2,true},
		{EFI_DXE_TRUST,2,true},
		{EFI_DXE_PROCESS_FV,3,false},
		{EFI_DXE_SET_MEMORY_CAPABILITIES,3,true},
	};
	bool complete=efi_dxe_service_count()==ARRAY_SIZE(expected);
	for(size_t i=0;i<ARRAY_SIZE(expected);i++){
		const efi_dxe_service*service=efi_dxe_service_get(expected[i].method);
		complete&=service&&service->method==expected[i].method&&service->arguments==expected[i].arguments&&
			service->needs_core==expected[i].needs_core&&(service->invoke||service->begin);
		for(size_t j=0;service&&j<i;j++)complete&=service!=efi_dxe_service_get(expected[j].method);
	}
	check(complete,"all 18 PI DXE methods have one registered handler and exact arity");
	check(efi_dxe_service_get(EFI_DXE_METHOD_COUNT)==NULL&&efi_dxe_argument_count(EFI_DXE_METHOD_COUNT)==0,
		"unsupported DXE methods are not fabricated as successful entries");
	check(efi_dxe_invoke(NULL,NULL,EFI_DXE_METHOD_COUNT,NULL)==EFI_UNSUPPORTED,
		"an unregistered DXE method reports EFI_UNSUPPORTED without dispatch");
}

static const efi_guid dependency_a={0x8f5b91e0,0x0d0a,0x4d73,{0x9b,0x1c,0x27,0x65,0x93,0xb4,0x0e,0x11}};
static const efi_guid dependency_b={0x8f5b91e0,0x0d0a,0x4d73,{0x9b,0x1c,0x27,0x65,0x93,0xb4,0x0e,0x12}};
static const efi_guid dependency_c={0x8f5b91e0,0x0d0a,0x4d73,{0x9b,0x1c,0x27,0x65,0x93,0xb4,0x0e,0x13}};
static const efi_guid dependency_d={0x8f5b91e0,0x0d0a,0x4d73,{0x9b,0x1c,0x27,0x65,0x93,0xb4,0x0e,0x14}};

typedef struct dependency_values{
	bool a,b,c,d;
	bool fail;
	unsigned calls;
}dependency_values;

static efi_status dependency_lookup(void*context,const efi_guid*guid,bool*present){
	dependency_values*values=context;
	values->calls++;
	if(values->fail)return EFI_DEVICE_ERROR;
	if(!memcmp(guid,&dependency_a,sizeof(*guid)))*present=values->a;
	else if(!memcmp(guid,&dependency_b,sizeof(*guid)))*present=values->b;
	else if(!memcmp(guid,&dependency_c,sizeof(*guid)))*present=values->c;
	else if(!memcmp(guid,&dependency_d,sizeof(*guid)))*present=values->d;
	else return EFI_NOT_FOUND;
	return EFI_SUCCESS;
}

static void dependency_opcode(uint8_t*bytes,size_t*size,uint8_t opcode){
	bytes[(*size)++]=opcode;
}

static void dependency_guid(uint8_t*bytes,size_t*size,const efi_guid*guid){
	memcpy(bytes+*size,guid,sizeof(*guid));
	*size+=sizeof(*guid);
}

static bool dependency_rejected(const void*bytes,size_t size,efi_status expected){
	efi_dxe_dependency dependency={0};
	efi_status status=efi_dxe_dependency_create(bytes,size,&dependency);
	bool clean=!dependency.bytes&&!dependency.size;
	efi_dxe_dependency_free(&dependency);
	return status==expected&&clean;
}

static void dependency_model(void){
	uint8_t bytes[96],ordering[sizeof(efi_guid)+2];
	size_t size=0;
	dependency_opcode(bytes,&size,EFI_DEP_PUSH);
	dependency_guid(bytes,&size,&dependency_a);
	dependency_opcode(bytes,&size,EFI_DEP_NOT);
	dependency_opcode(bytes,&size,EFI_DEP_PUSH);
	dependency_guid(bytes,&size,&dependency_b);
	dependency_opcode(bytes,&size,EFI_DEP_AND);
	dependency_opcode(bytes,&size,EFI_DEP_PUSH);
	dependency_guid(bytes,&size,&dependency_c);
	dependency_opcode(bytes,&size,EFI_DEP_PUSH);
	dependency_guid(bytes,&size,&dependency_d);
	dependency_opcode(bytes,&size,EFI_DEP_OR);
	dependency_opcode(bytes,&size,EFI_DEP_OR);
	dependency_opcode(bytes,&size,EFI_DEP_END);
	efi_dxe_dependency dependency={0};
	bool parsed=check(efi_dxe_dependency_create(bytes,size,&dependency)==EFI_SUCCESS,
		"parse nested NOT, AND, OR, PUSH and END grammar");
	if(parsed){
		dependency_values values={.a=false,.b=true};
		bool ready=false;
		check(efi_dxe_dependency_evaluate(&dependency,dependency_lookup,&values,false,&ready)==EFI_SUCCESS&&ready&&values.calls==4,
			"nested DEPEX evaluates a true branch from the protocol registry");
		values=(dependency_values){.a=true,.b=true};
		check(efi_dxe_dependency_evaluate(&dependency,dependency_lookup,&values,false,&ready)==EFI_SUCCESS&&!ready&&values.calls==4,
			"nested DEPEX evaluates NOT and AND without flattening precedence");
		values=(dependency_values){.a=true,.b=true,.c=true};
		check(efi_dxe_dependency_evaluate(&dependency,dependency_lookup,&values,false,&ready)==EFI_SUCCESS&&ready&&values.calls==4,
			"nested OR publishes readiness for a later protocol change");
		values.fail=true;
		check(efi_dxe_dependency_evaluate(&dependency,dependency_lookup,&values,false,&ready)==EFI_DEVICE_ERROR,
			"protocol lookup failure is propagated instead of reporting readiness");
	}
	efi_dxe_dependency_free(&dependency);
	const uint8_t constant_false[]={EFI_DEP_FALSE,EFI_DEP_END};
	bool constant=check(efi_dxe_dependency_create(constant_false,sizeof(constant_false),&dependency)==EFI_SUCCESS,
		"parse a constant Boolean DEPEX");
	if(constant){
		bool ready=true;
		check(efi_dxe_dependency_evaluate(&dependency,NULL,NULL,false,&ready)==EFI_SUCCESS&&!ready,
			"constant FALSE stays false without a protocol lookup");
	}
	efi_dxe_dependency_free(&dependency);
	uint8_t requested[sizeof(efi_guid)+3]={EFI_DEP_SOR,EFI_DEP_PUSH};
	memcpy(requested+2,&dependency_a,sizeof(dependency_a));
	requested[sizeof(requested)-1]=EFI_DEP_END;
	check(efi_dxe_dependency_create(requested,sizeof(requested),&dependency)==EFI_SUCCESS&&dependency.requested,
		"SOR keeps its explicit scheduling requirement");
	dependency_values requested_values={.a=true};
	bool ready=false;
	check(efi_dxe_dependency_evaluate(&dependency,dependency_lookup,&requested_values,false,&ready)==EFI_SUCCESS&&
		!ready&&!requested_values.calls,"SOR is false until explicitly scheduled");
	check(efi_dxe_dependency_evaluate(&dependency,dependency_lookup,&requested_values,true,&ready)==EFI_SUCCESS&&
		ready&&requested_values.calls==1,"scheduled SOR still evaluates protocol availability");
	efi_dxe_dependency_free(&dependency);
	ordering[0]=EFI_DEP_BEFORE;
	memcpy(ordering+1,&dependency_a,sizeof(dependency_a));
	ordering[sizeof(ordering)-1]=EFI_DEP_END;
	for(unsigned after=0;after<2;after++){
		ordering[0]=after?EFI_DEP_AFTER:EFI_DEP_BEFORE;
		check(efi_dxe_dependency_create(ordering,sizeof(ordering),&dependency)==EFI_SUCCESS&&
			dependency.kind==(after?EFI_DEPENDENCY_AFTER:EFI_DEPENDENCY_BEFORE)&&
			!memcmp(&dependency.target,&dependency_a,sizeof(dependency_a)),
			"BEFORE and AFTER preserve their named ordering target");
		check(efi_dxe_dependency_evaluate(&dependency,NULL,NULL,true,&ready)==EFI_UNSUPPORTED,
			"ordering constraints are never faked as Boolean readiness");
		efi_dxe_dependency_free(&dependency);
	}
	static const uint8_t end_only[]={EFI_DEP_END};
	static const uint8_t bad_and[]={EFI_DEP_TRUE,EFI_DEP_AND,EFI_DEP_END};
	static const uint8_t bad_not[]={EFI_DEP_NOT,EFI_DEP_END};
	static const uint8_t two_results[]={EFI_DEP_TRUE,EFI_DEP_TRUE,EFI_DEP_END};
	static const uint8_t trailing[]={EFI_DEP_TRUE,EFI_DEP_END,EFI_DEP_FALSE};
	static const uint8_t truncated_push[]={EFI_DEP_PUSH,0x01,0x02};
	static const uint8_t unknown_opcode[]={EFI_DEP_TRUE,0xff,EFI_DEP_END};
	check(dependency_rejected(NULL,1,EFI_INVALID_PARAMETER)&&
		dependency_rejected(end_only,sizeof(end_only),EFI_INVALID_PARAMETER)&&
		dependency_rejected(bad_and,sizeof(bad_and),EFI_INVALID_PARAMETER)&&
		dependency_rejected(bad_not,sizeof(bad_not),EFI_INVALID_PARAMETER)&&
		dependency_rejected(two_results,sizeof(two_results),EFI_INVALID_PARAMETER)&&
		dependency_rejected(trailing,sizeof(trailing),EFI_INVALID_PARAMETER)&&
		dependency_rejected(truncated_push,sizeof(truncated_push),EFI_INVALID_PARAMETER)&&
		dependency_rejected(unknown_opcode,sizeof(unknown_opcode),EFI_INVALID_PARAMETER),
		"malformed and truncated DEPEX programs fail without retaining storage");
	uint8_t*deep=malloc(EFI_DEP_STACK_LIMIT+2);
	if(check(deep!=NULL,"allocate a bounded DEPEX stack probe")){
		uint8_t oversized=EFI_DEP_END;
		memset(deep,EFI_DEP_TRUE,EFI_DEP_STACK_LIMIT+1);
		deep[EFI_DEP_STACK_LIMIT+1]=EFI_DEP_END;
		check(dependency_rejected(deep,EFI_DEP_STACK_LIMIT+2,EFI_OUT_OF_RESOURCES)&&
			dependency_rejected(&oversized,EFI_DEP_BYTES_LIMIT+1,EFI_OUT_OF_RESOURCES),
			"DEPEX evaluation stack and byte quota reject excess before dispatch");
	}
	free(deep);
}

static void gcd_model(void){
	efi_gcd_map map={0};
	if(!check(efi_gcd_map_create(&map,0x10000,false)==EFI_SUCCESS,"create bounded full-coverage GCD map"))return;
	efi_gcd_range value={.type=efi_gcd_mem_sys_mem,.capabilities=EFI_MEMORY_WB|EFI_MEMORY_XP,.attributes=EFI_MEMORY_WB};
	check(efi_gcd_map_change(&map,0x1000,0x4000,EFI_GCD_ADD,&value,NULL,NULL)==EFI_SUCCESS&&map.count==3,
		"add splits non-existent descriptors into sorted intervals");
	check(efi_gcd_map_change(&map,0x4000,0x2000,EFI_GCD_ADD,&value,NULL,NULL)==EFI_ACCESS_DENIED&&map.count==3,
		"a multi-descriptor conflict rolls back the whole mutation");
	uint64_t address=0;
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_any_search_bottom_up,efi_gcd_mem_sys_mem,12,0x1000,&address,1,2)==EFI_SUCCESS&&
		address==0x1000,"bottom-up aligned allocation tracks both owners");
	address=0;
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_any_search_top_down,efi_gcd_mem_sys_mem,12,0x1000,&address,3,0)==EFI_SUCCESS&&
		address==0x4000,"top-down allocation selects highest aligned interval");
	address=0x3fff;
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_max_addr_search_bottom_up,efi_gcd_mem_sys_mem,12,0x800,&address,4,0)==EFI_SUCCESS&&
		address==0x2000,"bounded bottom-up allocation treats maximum address inclusively");
	address=0x3fff;
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_max_addr_search_top_down,efi_gcd_mem_sys_mem,12,0x1000,&address,5,0)==EFI_SUCCESS&&
		address==0x3000,"bounded top-down allocation honors both maximum and alignment");
	address=0x2801;
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_addr,efi_gcd_mem_sys_mem,4,1,&address,6,0)==EFI_NOT_FOUND&&address==0x2801,
		"misaligned exact allocation preserves the caller address");
	check(efi_gcd_map_allocate(&map,efi_gcd_alloc_addr,efi_gcd_mem_non_exist,0,1,&address,6,0)==EFI_INVALID_PARAMETER,
		"non-existent space cannot be allocated");
	const efi_gcd_range*range=efi_gcd_map_find(&map,0x1001);
	check(range&&range->image==1&&range->device==2,"descriptor lookup returns real split owner metadata");
	efi_gcd_range empty={0};
	check(efi_gcd_map_change(&map,0x1000,0x4000,EFI_GCD_REMOVE,&empty,NULL,NULL)==EFI_ACCESS_DENIED,
		"removal cannot erase allocated resources");
	check(efi_gcd_map_change(&map,0x1000,0x4000,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_NOT_FOUND,
		"free with an unallocated hole rolls back all earlier intervals");
	range=efi_gcd_map_find(&map,0x1001);
	check(range&&range->image==1,"failed free preserves original ownership");
	unsigned calls=0;
	value.attributes=EFI_MEMORY_WB|EFI_MEMORY_XP;
	check(efi_gcd_map_change(&map,0x1000,0x4000,EFI_GCD_ATTRIBUTES,&value,reject_attributes,&calls)==EFI_ACCESS_DENIED&&calls==1,
		"real attribute backend failure aborts a complete transaction");
	range=efi_gcd_map_find(&map,0x1001);
	check(range&&range->attributes==EFI_MEMORY_WB,"failed backend does not publish false attributes");
	check(efi_gcd_map_change(&map,UINT64_MAX-3,8,EFI_GCD_ADD,&value,NULL,NULL)==EFI_UNSUPPORTED,
		"overflowing physical spans are rejected before allocation");
	check(efi_gcd_map_change(&map,0x1000,0x1000,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_SUCCESS&&
		efi_gcd_map_change(&map,0x2000,0x800,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_SUCCESS&&
		efi_gcd_map_change(&map,0x3000,0x1000,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_SUCCESS&&
		efi_gcd_map_change(&map,0x4000,0x1000,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_SUCCESS&&map.count==3,
		"all compatible free fragments coalesce without gaps");
	value=(efi_gcd_range){.type=efi_gcd_mem_mmio,.image=7,.firmware=true};
	check(efi_gcd_map_change(&map,0x8000,0x1000,EFI_GCD_ADD,&value,NULL,NULL)==EFI_SUCCESS&&
		efi_gcd_map_change(&map,0x8000,0x1000,EFI_GCD_FREE,&empty,NULL,NULL)==EFI_ACCESS_DENIED,
		"firmware-owned ranges survive arbitrary client free requests");
	efi_gcd_map_free(&map);
}

static void destroy_domain(efi_domain*domain){
	if(!domain)return;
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
	check(info.state==EFI_DOMAIN_DEAD&&info.pages==info.free_pages&&!domain->regions,
		"DXE teardown frees GCD, core/driver images, callback pins, FV snapshots and pools");
	efi_domain_unref(domain);
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void native(bool fault,bool secure){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain&&!efi_execution_tables_create(domain),"create a fresh real DXE Runtime"))goto done;
	log_debug("EFI DXE native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	efi_dxe_state*state=efi_provider_state(domain,EFI_PROVIDER_DXE);
	if(!check(state&&state->backing&&!state->core,"real service table is published before lazy core startup"))goto done;
	if(secure){
		uint8_t enabled=1;
		efi_status status=efi_variable_set(
			domain,L"SecureBoot",&gEfiGlobalVariableGuid,EFI_VARIABLE_ATTRIBUTE_BS_RT,sizeof(enabled),&enabled
		);
		if(!check(status==EFI_SUCCESS,"enable Secure Boot in the fresh Runtime"))goto done;
	}
	char*argv[]={fault?"/efi/dxe-fault.efi":"/efi/dxe-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-dxe-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	if(!check(child!=NULL,"load native ProcessFirmwareVolume/Dispatch/GCD caller"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start native DXE fixture");
		user_task_discard(child);
	}else{
		int code=-1;
		int result=task_join(child,&code);
		if(!fault&&(result||code||!pin->image_status_valid||
		   pin->image_status!=EFI_SUCCESS))
			log_error("EFI DXE probe outcome: join=%d exit=%d image_valid=%u status=0x%llx",
				result,code,pin->image_status_valid,
				(unsigned long long)pin->image_status);
		if(fault)check(!result&&code!=0,"a patched security callback fault terminates the whole EFI Runtime");
		else if(secure)check(!result&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"Secure Boot refuses to dispatch the unsigned drivers of an actual firmware volume");
		else check(!result&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"actual upstream-packed drivers execute with real PI ordering, trust and ownership");
	}
	task_put(pin);
	if(fault){
		efi_domain_info info={0};
		(void)efi_domain_query(domain,&info);
		check(info.state!=EFI_DOMAIN_LIVE,"callback fault actually aborts the Runtime before test cleanup");
	}else{
		check(!state->dispatching&&state->core&&state->core->state==EFI_IMAGE_RESIDENT&&!state->queue,
			"resident core survives caller exit and completed dispatch releases the activity lock");
		unsigned started=0,waiting=0,unloaded=0,failed_count=0;
		for(list*l=list_first(state->drivers);l;l=list_next(l)){
			container_val(driver,l,efi_dxe_driver,node);
			if(driver->state==EFI_DXE_STARTED)started++;
			else if(driver->state==EFI_DXE_WAITING)waiting++;
			else if(driver->state==EFI_DXE_UNLOADED)unloaded++;
			else if(driver->state==EFI_DXE_FAILED)failed_count++;
		}
		bool states_expected=secure?(!started&&!unloaded&&failed_count):
			(started==9&&waiting==1&&unloaded==1&&failed_count==1);
		if(!states_expected)
			log_error("EFI DXE driver states: started=%u waiting=%u unloaded=%u failed=%u",
				started,waiting,unloaded,failed_count);
		if(!states_expected)for(list*l=list_first(state->drivers);l;l=list_next(l)){
			container_val(driver,l,efi_dxe_driver,node);
			log_error("EFI DXE file=%02x type=%u state=%u result=0x%llx priority=%u no_depex=%d ready=%d requested=%d",
				(unsigned)driver->name.data4[7],(unsigned)driver->file_type,
				(unsigned)driver->state,(unsigned long long)driver->result,
				driver->priority,driver->no_dependency,driver->ready,driver->requested);
		}
		if(secure)check(states_expected,
			"Secure Boot leaves unsigned drivers failed and none started");
		else check(states_expected,
			"driver states retain PE/TE success, unloading, architecture barrier and failed entry");
		/* RAM may take any of its cache capabilities but is mapped write-back. */
		uint64_t types=EFI_MEMORY_UC|EFI_MEMORY_WC|EFI_MEMORY_WT|EFI_MEMORY_WB;
		bool ram=false,current=true;
		for(size_t i=0;state->maps_ready&&i<state->memory.count;i++){
			const efi_gcd_range*range=state->memory.ranges+i;
			if(range->type!=efi_gcd_mem_sys_mem||!(range->capabilities&EFI_MEMORY_WB))continue;
			ram=true;
			if((range->capabilities&types)!=types||(range->attributes&EFI_CACHE_ATTRIBUTE_MASK)!=EFI_MEMORY_WB)current=false;
		}
		check(ram&&current,"GCD system memory offers UC, WC, WT and WB with write-back current");
		uintn_t page=0;
		if(check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,1,&page)==EFI_SUCCESS,"allocate a page to retype through the GCD")){
			uint64_t args[]={page,PAGE_SIZE,EFI_MEMORY_UC};
			bool live=true;
#if defined(__aarch64__)
			uint64_t descriptor=0;
			if(domain->execution==EFI_EXECUTION_EL1)live=false;
#endif
			efi_status status=efi_dxe_gcd(state,EFI_DXE_SET_MEMORY_ATTRIBUTES,args);
#if defined(__aarch64__)
			if(!live)live=efi_arm64_cpu_peek_leaf(domain,ARM64_STAGE1_EL1,page,&descriptor)&&((descriptor>>2)&7U)==1;
#endif
			check(status==EFI_SUCCESS&&live,"GCD SetMemorySpaceAttributes UC is in the live tables when it returns");
			args[2]=EFI_MEMORY_WB;
			(void)efi_dxe_gcd(state,EFI_DXE_SET_MEMORY_ATTRIBUTES,args);
			(void)efi_domain_free_pages(domain,page,1);
		}
	}
done:
	destroy_domain(domain);
}

static int dxe_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/dxe-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	services_model();
	dependency_model();
	gcd_model();
	// threads made on first use stay, and their stacks may be vmalloc areas
	native(false,false);
	size_t vmalloc_before=vmalloc_reserved();
	native(false,false);
	check(vmalloc_reserved()==vmalloc_before,
		"apriori and DEPEX dispatch release every vmalloc reservation");
	native(false,true);
	check(vmalloc_reserved()==vmalloc_before,
		"refused Secure Boot dispatch releases every vmalloc reservation");
	native(true,false);
	log_info("EFI DXE self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_dxe,"efi-dxe","PI DXE Services, GCD and real driver dependency dispatch",dxe_selftest,SELFTEST_ALLOW_ENODEV);
