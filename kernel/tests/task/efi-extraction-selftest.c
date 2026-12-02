/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-extraction-test"
#include"../../uefi/providers/decompress/decompress-private.h"
#include"../../uefi/execution/execution-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/firmware/efi-volume.h>
#include"../../../utils/efi-fixtures/extraction-contract.h"

static unsigned passed,failed;
static const efi_guid control_guid=EFI_EXTRACT_CONTROL_GUID;

typedef enum extraction_native_kind{
	EXTRACTION_NATIVE_NORMAL,
	EXTRACTION_NATIVE_FAULT,
	EXTRACTION_NATIVE_REMOVED,
}extraction_native_kind;

typedef struct removal_work{
	efi_domain*domain;
	efi_status result;
	bool stop;
}removal_work;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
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
		"all extraction mappings, decoder state, producer pins and retained FV snapshots are released");
	efi_domain_unref(domain);
}

static void*read_fixture(const char*path,size_t*size){
	file*f=NULL;
	void*bytes=NULL;
	if(file_open(NULL,&f,path,FILE_READ))return NULL;
	if(file_get_size(f,size)||!*size||*size>1024*1024)goto done;
	if((bytes=malloc(*size))&&file_pread(f,0,bytes,*size)){
		free(bytes);
		bytes=NULL;
	}
done:
	file_unref(f);
	return bytes;
}

static void direct_decoder(void){
	size_t size=0,reference_size=0;
	void*source=read_fixture("/efi/codec-uefi.bin",&size),*reference=read_fixture("/efi/codec-reference.bin",&reference_size);
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	uintn_t input=0,output=0,scratch=0,parameters=0,interface=0;
	if(!check(source&&reference&&domain&&!efi_execution_tables_create(domain),"prepare a real independent decoder and upstream fixture"))goto done;
	if(!check(efi_protocol_first(domain,&gEfiDecompressProtocolGuid,&interface)==EFI_SUCCESS&&
		efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&parameters)==EFI_SUCCESS,
		"find the real standard protocol and allocate output parameters"))goto done;
	size_t input_pages=round_up(size,PAGE_SIZE)/PAGE_SIZE;
	size_t output_pages=round_up(reference_size,PAGE_SIZE)/PAGE_SIZE;
	size_t scratch_size=uefi_decompress_scratch_size(),scratch_pages=round_up(scratch_size,PAGE_SIZE)/PAGE_SIZE;
	if(!check(efi_domain_allocate_owned(domain,efi_bs_data,input_pages,VM_READ,&input)==EFI_SUCCESS&&
		efi_domain_allocate_owned(domain,efi_bs_data,output_pages,VM_READ|VM_WRITE,&output)==EFI_SUCCESS&&
		efi_domain_allocate_owned(domain,efi_bs_data,scratch_pages,VM_READ|VM_WRITE,&scratch)==EFI_SUCCESS,
		"caller owns every source, destination and scratch page"))goto done;
	memcpy((void*)mm_phys_to_virt(input),source,size);
	uint64_t info[]={interface,input,size,parameters,parameters+sizeof(uint32_t)};
	check(efi_provider_invoke(domain,EFI_PROVIDER_DECOMPRESS,EFI_DECOMPRESS_GET_INFO,info)==EFI_SUCCESS,
		"GetInfo executes without temporary allocator storage");
	uint32_t values[2]={0};
	check(!mm_copy_from_user(domain->mm,values,parameters,sizeof(values))&&values[0]==reference_size&&values[1]==scratch_size,
		"protocol sizes match the independent input and actual implementation scratch size");
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	uint64_t generation=domain->memory_generation;
	uint64_t args[]={interface,input,size,output,reference_size,scratch,scratch_size};
	check(efi_provider_invoke(domain,EFI_PROVIDER_DECOMPRESS,EFI_DECOMPRESS_DECODE,args)==EFI_SUCCESS&&
		!memcmp((void*)mm_phys_to_virt(output),reference,reference_size),"real protocol decoding matches all uncompressed bytes");
	(void)efi_domain_query(domain,&after);
	check(generation==domain->memory_generation&&efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after),
		"Decompress does not allocate, release or remap EFI memory");
	args[6]=scratch_size-1;
	check(efi_provider_invoke(domain,EFI_PROVIDER_DECOMPRESS,EFI_DECOMPRESS_DECODE,args)==EFI_INVALID_PARAMETER,
		"scratch extent is validated even though its writable fields never become trusted state");
done:
	destroy_domain(domain);
	free(source);
	free(reference);
}

static int removal_worker(void*context){
	removal_work*work=context;
	work->result=EFI_TIMEOUT;
	selftest_wait_while(!__atomic_load_n(&work->stop,__ATOMIC_ACQUIRE)){
		uintn_t address=0;
		extraction_fixture_control control;
		if(efi_protocol_first(work->domain,&control_guid,&address)==EFI_SUCCESS&&
			!mm_copy_from_user(work->domain->mm,&control,address,sizeof(control))&&control.phase==1){
			work->result=efi_firmware_volume_remove(work->domain,(uintn_t)control.volume_handle);
			(void)mm_copy_to_user(work->domain->mm,address+offsetof(extraction_fixture_control,removal_status),&work->result,sizeof(work->result));
			uint32_t phase=2;
			__atomic_thread_fence(__ATOMIC_RELEASE);
			(void)mm_copy_to_user(work->domain->mm,address+offsetof(extraction_fixture_control,phase),&phase,sizeof(phase));
			return 0;
		}
		task_msleep(1);
	}
	return 0;
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void native(const void*bytes,size_t size,extraction_native_kind kind){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	task*worker=NULL;
	removal_work work={.domain=domain,.result=EFI_NOT_READY};
	if(!check(domain&&!efi_execution_tables_create(domain),"prepare actual native codec/FV extraction environment"))goto done;
	log_debug("EFI extraction native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	uintn_t volume=0;
	if(!check(efi_firmware_volume_publish(domain,bytes,size,0,&volume)==EFI_SUCCESS,"publish real standard/CRC/Tiano/custom GenFv files"))goto done;
	if(kind==EXTRACTION_NATIVE_REMOVED){
		worker=task_create_kernel_ex("fv-remove",removal_worker,&work,TASK_PRIORITY_DEFAULT,false);
		if(!worker||task_start(worker)){
			check(false,"start actual concurrent FV removal worker");
			if(worker)task_free(worker);
			worker=NULL;
			goto done;
		}
	}
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	list*regions=domain->regions;
	char*argv[]={kind==EXTRACTION_NATIVE_FAULT?"/efi/extraction-fault.efi":
		kind==EXTRACTION_NATIVE_REMOVED?"/efi/extraction-removed.efi":"/efi/extraction-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-extraction",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	if(!check(child!=NULL,"load real native caller and embedded resident DXE extractor"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start native extraction fixture");
		user_task_discard(child);
	}else{
		int code=-1;
		int result=task_join(child,&code);
		if(kind==EXTRACTION_NATIVE_FAULT)check(!result&&code!=0,"attempted input mutation faults only the EFI Runtime");
		else check(!result&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native protocol calls, nested callbacks, source identity and real child execution pass");
	}
	task_put(pin);
	if(kind==EXTRACTION_NATIVE_FAULT){
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when after.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
			do{
				(void)efi_domain_query(domain,&after);
				if(after.state==EFI_DOMAIN_DEAD)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(after.state==EFI_DOMAIN_DEAD&&after.pages==after.free_pages&&!domain->regions,
			"callback fault unwinds pending extraction, immutable snapshots and all Runtime mappings");
	}else if(kind==EXTRACTION_NATIVE_NORMAL){
		(void)efi_domain_query(domain,&after);
		check(after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after)&&domain->regions==regions,
			"all successful/failed decoder outputs, argument pages and source mappings return to baseline");
	}
done:
	__atomic_store_n(&work.stop,true,__ATOMIC_RELEASE);
	if(worker){
		int code=-1;
		check(!task_join(worker,&code)&&!code&&work.result==EFI_SUCCESS,"actual removal completes while a resident extraction callback is running");
	}
	destroy_domain(domain);
}

static int extraction_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/extraction-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	direct_decoder();
	size_t size=0;
	void*bytes=read_fixture("/efi/fv-extract.fv",&size);
	if(check(bytes!=NULL,"read unmodified upstream-packed extraction firmware volume")){
		native(bytes,size,EXTRACTION_NATIVE_NORMAL);
		native(bytes,size,EXTRACTION_NATIVE_REMOVED);
		native(bytes,size,EXTRACTION_NATIVE_FAULT);
	}
	free(bytes);
	log_info("EFI extraction self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_extraction,"efi-extraction","UEFI/Tiano/CRC and resident GUID extraction",extraction_selftest,SELFTEST_ALLOW_ENODEV);
