/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-fv2-test"
#include"../../uefi/providers/firmware-volume/volume-private.h"
#include"../../uefi/execution/execution-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include"../../../utils/efi-fixtures/fv2-contract.h"

static unsigned passed,failed;
static const efi_guid file_guid=EFI_FV2_FIXTURE_FILE_GUID;

typedef struct fv2_outputs{
	uint64_t attributes;
	uintn_t size;
	uintn_t buffer;
	uint8_t type;
	uint32_t file_attributes;
	uint32_t authentication;
	efi_guid name;
	efi_fv_cursor cursor;
	uint8_t short_buffer[8];
}fv2_outputs;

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
		"teardown frees all volume backing, snapshots, tombstones and source pins");
	efi_domain_unref(domain);
}

static void metadata(const void*bytes,size_t size){
	efi_domain*a=efi_domain_create(10,EFI_EXECUTION_EL0),*b=efi_domain_create(10,EFI_EXECUTION_EL0);
	uintn_t root=0,child=0,scratch=0,foreign=0;
	if(!check(a&&b&&!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"create two independently prepared FV2 Runtimes"))goto done;
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(a,&before);
	list*original_regions=a->regions;
	uint8_t invalid[sizeof(efi_fv_header)]={0};
	root=UINTN_MAX;
	check(efi_firmware_volume_publish(a,invalid,sizeof(invalid),0,&root)==EFI_VOLUME_CORRUPTED&&root==UINTN_MAX,
		"invalid FV input cannot publish a protocol or modify the output handle");
	(void)efi_domain_query(a,&after);
	check(efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after)&&a->regions==original_regions,
		"failed publication leaves no stub, source region or protocol page");
	root=0;
	if(!check(efi_firmware_volume_publish(a,bytes,size,0,&root)==EFI_SUCCESS&&root,"publish actual upstream FV and DevicePath atomically"))goto done;
	if(!check(
		efi_firmware_volume_publish(a,bytes,size,root,&child)==EFI_SUCCESS&&child!=root,
		"publish a real child FV with private parent identity"
	))goto done;
	check(efi_firmware_volume_publish(b,bytes,size,root,&foreign)==EFI_NOT_FOUND&&!foreign,"parent handles cannot cross Runtimes");
	uintn_t interface=0,path=0;
	check(efi_protocol_lookup(a,root,&gEfiFirmwareVolume2ProtocolGuid,&interface)==EFI_SUCCESS&&interface==root&&
		efi_protocol_lookup(a,root,&gEfiDevicePathProtocolGuid,&path)==EFI_SUCCESS,
		"both standard interfaces reference the same actual handle");
	efi_firmware_volume2_protocol protocol;
	check(!mm_copy_from_user(a->mm,&protocol,child,sizeof(protocol))&&(uintn_t)protocol.parent==root,
		"the writable child interface carries the correct ParentHandle ABI");
	memmap_device_path memory;
	check(!mm_copy_from_user(a->mm,&memory,path,sizeof(memory))&&memory.header.sub_type==HW_MEMMAP_DP&&
		memory.ending.uintn-memory.starting.uintn+1==size,"DevicePath describes the real copied physical FV span");
	uint8_t byte=0;
	check(mm_copy_to_user(a->mm,memory.starting.uintn,&byte,sizeof(byte))==EFAULT,"the source snapshot is genuinely readonly in EFI mappings");
	check(efi_domain_free_pool(a,root)==EFI_INVALID_PARAMETER&&efi_domain_free_pages(a,memory.starting.uintn,1)==EFI_NOT_FOUND,
		"protocol/source objects cannot be freed through AllocatePool or AllocatePages interfaces");
	if(!check(efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&scratch)==EFI_SUCCESS&&
		efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&foreign)==EFI_SUCCESS,"allocate independent real protocol output pages"))goto done;
	fv2_outputs*out=(void*)mm_phys_to_virt(scratch);
	uint64_t args[7]={root,scratch+offsetof(fv2_outputs,attributes)};
	check(efi_provider_invoke(a,EFI_PROVIDER_FIRMWARE_VOLUME,EFI_FV_GET_ATTRIBUTES,args)==EFI_SUCCESS&&
		(out->attributes&EFI_FV2_READ_STATUS),"method dispatch returns actual private volume attributes");
	args[1]=foreign;
	check(efi_provider_invoke(a,EFI_PROVIDER_FIRMWARE_VOLUME,EFI_FV_GET_ATTRIBUTES,args)==EFI_INVALID_PARAMETER,
		"method outputs cannot write another Runtime's physical backing");
	args[1]=scratch;
	check(efi_provider_invoke(b,EFI_PROVIDER_FIRMWARE_VOLUME,EFI_FV_GET_ATTRIBUTES,args)==EFI_INVALID_PARAMETER,
		"cached This cannot identify a volume in another Runtime");
	out->name=file_guid;
	out->buffer=scratch+offsetof(fv2_outputs,short_buffer);
	out->size=sizeof(out->short_buffer);
	uint64_t read_args[]={
		root,scratch+offsetof(fv2_outputs,name),scratch+offsetof(fv2_outputs,buffer),scratch+offsetof(fv2_outputs,size),
		scratch+offsetof(fv2_outputs,type),scratch+offsetof(fv2_outputs,file_attributes),scratch+offsetof(fv2_outputs,authentication),
	};
	check(efi_provider_invoke(a,EFI_PROVIDER_FIRMWARE_VOLUME,EFI_FV_READ_FILE,read_args)==EFI_WARN_BUFFER_TOO_SMALL&&
		out->size>sizeof(out->short_buffer)&&out->type==EFI_FV_FILE_APPLICATION,"short native protocol outputs retain the complete required size");
	check(efi_firmware_volume_remove(a,root)==EFI_ACCESS_DENIED,"a live child prevents parent removal");
	check(efi_firmware_volume_remove(a,child)==EFI_SUCCESS,"remove the child before its parent");
	args[0]=child;
	args[1]=scratch;
	check(efi_provider_invoke(a,EFI_PROVIDER_FIRMWARE_VOLUME,EFI_FV_GET_ATTRIBUTES,args)==EFI_NO_MEDIA,
		"removed This remains a tombstone and cannot access released source memory");
	check(efi_firmware_volume_remove(a,child)==EFI_NOT_FOUND,"duplicate removal has no release side effects");
	uintn_t changed_path=scratch+PAGE_SIZE/2;
	void*path_copy=NULL;
	size_t path_size=0;
	bool copied=efi_protocol_read_path(a,path,&path_copy,&path_size)==EFI_SUCCESS&&path_size<=PAGE_SIZE/2&&
		!mm_copy_to_user(a->mm,changed_path,path_copy,path_size);
	free(path_copy);
	if(!check(copied,"prepare a valid replacement path at a distinct interface address"))goto done;
	check(efi_protocol_modify(a,root,&gEfiDevicePathProtocolGuid,path,changed_path,false)==EFI_SUCCESS,
		"replace one interface to exercise an atomic uninstall failure");
	check(efi_firmware_volume_remove(a,root)!=EFI_SUCCESS&&
		efi_protocol_lookup(a,root,&gEfiFirmwareVolume2ProtocolGuid,&interface)==EFI_SUCCESS&&interface==root,
		"failed pair removal preserves the still-live FV2 interface");
	check(efi_protocol_modify(a,root,&gEfiDevicePathProtocolGuid,changed_path,path,false)==EFI_SUCCESS&&
		efi_firmware_volume_remove(a,root)==EFI_SUCCESS,"restore and remove the exact original interface pair");
done:
	destroy_domain(b);
	destroy_domain(a);
}

static void quota(const void*bytes,size_t size){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain&&!efi_execution_tables_create(domain),"prepare bounded lifetime cursor/address quota test"))goto done;
	unsigned removed=0;
	for(unsigned i=0;i<EFI_FV_VOLUME_LIMIT;i++){
		uintn_t handle=0;
		if(efi_firmware_volume_publish(domain,bytes,size,0,&handle)!=EFI_SUCCESS||efi_firmware_volume_remove(domain,handle)!=EFI_SUCCESS)break;
		removed++;
	}
	check(removed==EFI_FV_VOLUME_LIMIT,"removed source storage is reclaimed while old interface addresses remain reserved");
	uintn_t handle=0;
	check(efi_firmware_volume_publish(domain,bytes,size,0,&handle)==EFI_OUT_OF_RESOURCES&&!handle,
		"tombstone quota is enforced before an old This or cursor could alias a new volume");
done:
	destroy_domain(domain);
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void native(const void*bytes,size_t size,bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	uintn_t root=0,child_volume=0;
	void*snapshot=NULL;
	if(!check(domain&&!efi_execution_tables_create(domain),"prepare real EFI FV2 native execution"))goto done;
	log_debug("EFI FV2 native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	snapshot=malloc(size);
	if(!check(snapshot!=NULL,"allocate a temporary publication input"))goto done;
	memcpy(snapshot,bytes,size);
	if(!check(
		efi_firmware_volume_publish(domain,snapshot,size,0,&root)==EFI_SUCCESS&&
		efi_firmware_volume_publish(domain,snapshot,size,root,&child_volume)==EFI_SUCCESS,
		"publish both actual firmware volumes before native execution"
	))goto done;
	memzero(snapshot,size);
	free(snapshot);
	snapshot=NULL;
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	list*first_region=domain->regions;
	char*argv[]={fault?"/efi/fv2-fault.efi":"/efi/fv2-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-fv2-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	if(!check(child!=NULL,"load actual native FV2/driver-hook/LoadImage fixture"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start native FV2 fixture");
		user_task_discard(child);
	}else{
		int code=-1;
		int result=task_join(child,&code);
		if(fault)check(!result&&code!=0,"a resident ReadSection callback fault terminates only its EFI Runtime");
		else check(!result&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"all eight FV2 methods, patchable sources, real child execution and callback pins pass");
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
		check(after.state==EFI_DOMAIN_DEAD&&after.pages==after.free_pages&&!domain->regions,
			"actual callback fault unwinds the whole Runtime before external test cleanup");
	}else{
		(void)efi_domain_query(domain,&after);
		check(after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after)&&domain->regions==first_region,
			"successful, malformed and changed FV sources release all transient mappings and pools");
	}
done:
	free(snapshot);
	destroy_domain(domain);
}

static int fv2_selftest(void){
	file*f=NULL,*probe=NULL;
	if(file_open(NULL,&f,"/efi/fv-sample.fv",FILE_READ))return ENODEV;
	if(file_open(NULL,&probe,"/efi/fv2-probe.efi",FILE_ROX)){
		file_unref(f);
		return ENODEV;
	}
	file_unref(probe);
	passed=failed=0;
	size_t size=0;
	void*bytes=NULL;
	if(!check(!file_get_size(f,&size)&&size&&size<=EFI_FV_BYTES_LIMIT,"bound the real GenFv input"))goto done;
	bytes=malloc(size);
	if(!check(bytes&&!file_pread(f,0,bytes,size),"read unmodified GenSec/GenFfs/GenFv output"))goto done;
	metadata(bytes,size);
	quota(bytes,size);
	native(bytes,size,false);
	native(bytes,size,true);
done:
	free(bytes);
	file_unref(f);
	log_info("EFI FV2 self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_fv2,"efi-fv2","PI FV2 interfaces, image sources and callback lifetime",fv2_selftest,SELFTEST_ALLOW_ENODEV);
