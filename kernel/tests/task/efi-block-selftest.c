/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-block-test"
#include<kernel/tests/selftest.h>
#include"efi-block-selftest-private.h"
#include"../../uefi/providers/discovery.h"

static unsigned passed,failed;

bool efi_block_test_check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

efi_status efi_block_test_invoke(efi_domain*domain,efi_block_method method,const uint64_t*args){
	return efi_provider_invoke(domain,EFI_PROVIDER_BLOCK,method,args);
}

bool efi_block_test_interfaces(efi_domain*domain,uint64_t id,efi_media_test_interfaces*interfaces){
	memset(interfaces,0,sizeof(*interfaces));
	void*path=NULL;
	size_t size=0;
	efi_status status=efi_provider_device(domain,EFI_PROVIDER_DEVICE_BLOCK,id,&interfaces->handle,&path,&size);
	free(path);
	if(status!=EFI_SUCCESS)return false;
	if(efi_protocol_lookup(domain,interfaces->handle,&gEfiBlockIoProtocolGuid,&interfaces->block))return false;
	if(efi_protocol_lookup(domain,interfaces->handle,&gEfiBlockIo2ProtocolGuid,&interfaces->block2))return false;
	if(efi_protocol_lookup(domain,interfaces->handle,&gEfiDiskIoProtocolGuid,&interfaces->disk))return false;
	if(efi_protocol_lookup(domain,interfaces->handle,&gEfiDiskIo2ProtocolGuid,&interfaces->disk2))return false;
	efi_block_io_protocol block;
	if(mm_copy_from_user(domain->mm,&block,interfaces->block,sizeof(block)))return false;
	return !mm_copy_from_user(domain->mm,&interfaces->media,(uintn_t)block.media,sizeof(interfaces->media));
}

bool efi_block_test_idle(efi_domain*domain){
	efi_block_state*state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	/* A terminated Runtime, for one an OOM victim, has already dropped it. */
	if(!state)return efi_block_test_check(false,"the Runtime keeps its media provider state");
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when idle",__FILE__,__LINE__);
		do{
			spinlock_lock(&state->queue_lock);
			bool idle=!state->worker_present&&!state->worker_starting&&!state->request_count;
			spinlock_unlock(&state->queue_lock);
			if(idle)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

bool efi_block_test_wait_gate(efi_block_fixture*fixture,block_fixture_slot slot){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when efi_block_fixture_gate_entered(fixture,slot)",__FILE__,__LINE__);
		do{
			if(efi_block_fixture_gate_entered(fixture,slot))return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

bool efi_block_test_wait_status(efi_domain*domain,uintn_t token,efi_status wanted){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !mm_copy_from_user(domain->mm,&value,token,sizeof(value))&&value.status==wanted",__FILE__,__LINE__);
		do{
			efi_block_io2_token value;
			if(!mm_copy_from_user(domain->mm,&value,token,sizeof(value))&&value.status==wanted)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static void context_release(void*domain){
	efi_domain_unref(domain);
}

static void native_test(efi_block_fixture*fixture,efi_domain*domain){
	if(!efi_block_test_check(!efi_block_fixture_markers_install(fixture,domain),"publish only isolated device markers for the native probe"))return;
	uint64_t started=timer_read_milliseconds();
	char*argv[]={"/efi/block-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-block-probe",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),context_release);
	if(efi_block_test_check(child!=NULL,"prepare the native BlockIo/2 and DiskIo/2 contract")){
		task*pin=task_get(child);
		int r=task_start(child),code=-1;
		if(r){
			efi_block_test_check(false,"start the native media protocol fixture");
			user_task_discard(child);
		}else efi_block_test_check(
			!selftest_task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
			"native geometry, partition, RMW, protection, token and scratch restoration checks pass"
		);
		task_put(pin);
	}
	log_debug("EFI block native probe elapsed: %llu ms",(unsigned long long)(timer_read_milliseconds()-started));
	efi_block_test_check(efi_block_test_idle(domain),"native token completion leaves no media worker or disk pin");
	efi_block_test_check(!efi_block_fixture_markers_remove(fixture,domain),"remove marker protocols and their private page");
}

static void ownership_test(efi_block_fixture*fixture,efi_domain*domain){
	efi_domain*other=efi_domain_create(9,EFI_EXECUTION_EL0);
	uintn_t scratch=0;
	efi_media_test_interfaces first,second;
	if(!efi_block_test_check(other&&!efi_execution_tables_create(other),"prepare an independent media Runtime"))goto done;
	if(!efi_block_test_check(
		efi_block_test_interfaces(domain,fixture->disks[BLOCK_PARENT_512]->registry_id,&first)&&
		efi_block_test_interfaces(other,fixture->disks[BLOCK_PARENT_512]->registry_id,&second),
		"two Runtime views describe the same physical disk"
	))goto done;
	if(!efi_block_test_check(!efi_domain_allocate_owned(other,efi_bs_data,1,VM_READ|VM_WRITE,&scratch),"allocate the foreign-view output"))goto done;
	uint64_t args[8]={first.block,first.media.media_id,8,512,scratch};
	efi_block_test_check(
		efi_block_test_invoke(other,EFI_BLOCK_READ,args)==EFI_INVALID_PARAMETER,"foreign media This never selects another Runtime's device"
	);
	args[0]=second.disk2,args[1]=second.media.media_id,args[3]=1,args[4]=1,args[5]=scratch;
	efi_block_test_check(efi_block_test_invoke(other,EFI_DISK_READ_EX,args)==EFI_INVALID_PARAMETER,"malformed tokens are rejected before hardware access");
	fixture->backends[EFI_BLOCK_FIXTURE_512].notify_on_reset=true;
	args[0]=first.block,args[1]=1;
	efi_block_test_check(
		!efi_block_test_invoke(domain,EFI_BLOCK_RESET,args),"synchronous reset can notify inventory without recursing into its hardware queue"
	);
	fixture->backends[EFI_BLOCK_FIXTURE_512].notify_on_reset=false;
	efi_media_test_interfaces after;
	efi_block_test_check(
		efi_block_test_interfaces(domain,fixture->disks[BLOCK_PARENT_512]->registry_id,&after)&&after.media.media_id==first.media.media_id,
		"policy inventory changes preserve the physical MediaId"
	);
done:
	if(other){
		efi_block_test_check(!efi_domain_destroy(other),"destroy the independent Runtime without holding the physical disk open");
		efi_domain_unref(other);
	}
}

static void partition_identity_test(efi_block_fixture*fixture,efi_domain*domain){
	gendisk*partition=fixture->disks[BLOCK_PARTITION_512];
	void*path=NULL;
	size_t length=0;
	uintn_t handle=0;
	uintn_t info_interface=0;
	efi_partition_info_protocol info;
	harddrive_device_path*harddrive=NULL;
	if(!efi_block_test_check(
		efi_provider_device(domain,EFI_PROVIDER_DEVICE_BLOCK,partition->registry_id,&handle,&path,&length)==EFI_SUCCESS,
		"publish the MBR partition for firmware identity checks"
	))return;
	for(size_t offset=0;offset+sizeof(efi_device_path_protocol)<=length;){
		efi_device_path_protocol*node=(void*)((uint8_t*)path+offset);
		if(node->length<sizeof(*node)||node->length>length-offset)break;
		if(node->type==MEDIA_DEVICE_PATH&&node->sub_type==MEDIA_HARDDRIVE_DP)harddrive=(void*)node;
		offset+=node->length;
	}
	efi_block_test_check(
		harddrive&&harddrive->header.length==sizeof(*harddrive)&&
		harddrive->part_number==partition->partition.number&&
		harddrive->part_start==partition->partition.start_lba&&
		harddrive->part_size==partition->partition.size_lba&&
		harddrive->mbr_type==MBR_TYPE_PCAT&&
		harddrive->signature_type==SIGNATURE_TYPE_MBR&&
		!memcmp(harddrive->signature,&partition->partition.mbr_disk_signature,sizeof(uint32_t)),
		"retain MBR partition number, geometry and disk signature in DevicePath"
	);
	free(path);
	efi_block_test_check(
		!efi_protocol_lookup(domain,handle,&gEfiPartitionInfoProtocolGuid,&info_interface)&&info_interface,
		"publish EFI PartitionInfo for the MBR partition"
	);
	efi_block_test_check(
		info_interface&&!mm_copy_from_user(domain->mm,&info,info_interface,sizeof(info))&&
		info.revision==EFI_PARTITION_INFO_PROTOCOL_REVISION&&
		info.type==EFI_PARTITION_MBR&&info.system&&
		!memcmp(&info.info.mbr,partition->partition.mbr_entry,sizeof(info.info.mbr)),
		"preserve the real MBR entry and ESP marker in EFI PartitionInfo"
	);
	uintn_t passthru=0;
	efi_block_test_check(
		efi_protocol_lookup(domain,handle,&gEfiExtScsiPassThruProtocolGuid,&passthru)==EFI_UNSUPPORTED&&
		efi_protocol_lookup(domain,handle,&gEfiNvmExpressPassThruProtocolGuid,&passthru)==EFI_UNSUPPORTED,
		"partition handles do not publish SCSI or NVMe pass-through"
	);
}

static void reappearance_test(efi_block_fixture*fixture,efi_domain*domain){
	efi_block_state*state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	gendisk*disk=fixture->disks[BLOCK_PARENT_512];
	efi_block_device*device=NULL;
	uintn_t interface=0,handle=0;
	if(!state||!disk){
		(void)efi_block_test_check(false,"prepare a live media handle for reappearance");
		return;
	}
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(found,l,efi_block_device,node);
		if(found->id==disk->registry_id){
			device=found;
			break;
		}
	}
	if(device){
		handle=device->backing;
		device->present=false;
		device->seen=false;
		state->generation=0;
	}
	mutex_unlock(&state->devices_lock);
	if(device)efi_protocol_remove_handle(domain,handle);
	int r=device?efi_providers_refresh(domain):ENOENT;
	efi_block_test_check(
		!r&&device->present&&
		!efi_protocol_lookup(domain,handle,&gEfiBlockIoProtocolGuid,&interface)&&interface,
		"a returning disk restores present state and reinstalls its EFI handle"
	);
}

static __attribute__((noinline)) void gpt_partition_identity_test(
	efi_block_fixture*fixture,efi_domain*domain
){
	gendisk*partition=fixture->disks[BLOCK_PARTITION_4096];
	void*path=NULL;
	size_t length=0;
	uintn_t handle=0,info_interface=0;
	harddrive_device_path*harddrive=NULL;
	efi_partition_info_protocol info;
	if(!efi_block_test_check(
		efi_provider_device(domain,EFI_PROVIDER_DEVICE_BLOCK,partition->registry_id,&handle,&path,&length)==EFI_SUCCESS,
		"publish the GPT partition for firmware identity checks"
	))return;
	for(size_t offset=0;offset+sizeof(efi_device_path_protocol)<=length;){
		efi_device_path_protocol*node=(void*)((uint8_t*)path+offset);
		if(node->length<sizeof(*node)||node->length>length-offset)break;
		if(node->type==MEDIA_DEVICE_PATH&&node->sub_type==MEDIA_HARDDRIVE_DP)harddrive=(void*)node;
		offset+=node->length;
	}
	efi_block_test_check(
		harddrive&&harddrive->part_number==partition->partition.number&&
		harddrive->part_start==partition->partition.start_lba&&
		harddrive->part_size==partition->partition.size_lba&&
		harddrive->mbr_type==MBR_TYPE_EFI_PARTITION_TABLE_HEADER&&
		harddrive->signature_type==SIGNATURE_TYPE_GUID&&
		!memcmp(harddrive->signature,partition->partition.unique_guid,16),
		"preserve GPT partition geometry and unique GUID in DevicePath"
	);
	free(path);
	efi_block_test_check(
		!efi_protocol_lookup(domain,handle,&gEfiPartitionInfoProtocolGuid,&info_interface)&&info_interface,
		"publish EFI PartitionInfo for the GPT partition"
	);
	efi_block_test_check(
		info_interface&&!mm_copy_from_user(domain->mm,&info,info_interface,sizeof(info))&&
		info.revision==EFI_PARTITION_INFO_PROTOCOL_REVISION&&
		info.type==EFI_PARTITION_GPT&&info.system&&
		!memcmp(&info.info.gpt,partition->partition.gpt_entry,sizeof(info.info.gpt)),
		"preserve the real GPT entry and ESP marker in EFI PartitionInfo"
	);
}

static int efi_block_selftest(void){
	passed=failed=0;
	selftest_watchdog_arm(selftest_wait_budget());
	efi_domain*background=efi_domain_default_get();
	efi_block_fixture*fixture=zalloc(sizeof(*fixture));
	efi_domain*domain=NULL;
	if(background)efi_provider_discovery_stop(background);
	if(!efi_block_test_check(fixture&&!efi_block_fixture_create(fixture),"create real MBR/GPT memory-backed media fixtures"))goto done;
	domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!efi_block_test_check(domain&&!efi_execution_tables_create(domain),"initialize all media providers before filesystem providers"))goto done;
	native_test(fixture,domain);
	reappearance_test(fixture,domain);
	ownership_test(fixture,domain);
	partition_identity_test(fixture,domain);
	gpt_partition_identity_test(fixture,domain);
	efi_block_batch_tests(fixture,domain);
	efi_block_async_tests(fixture,domain);
done:
	if(domain){
		(void)efi_block_fixture_markers_remove(fixture,domain);
		efi_block_test_check(!efi_domain_destroy(domain),"drain all media requests before tearing down Runtime mappings");
		efi_domain_unref(domain);
	}
	if(fixture){
		efi_block_test_check(!efi_block_fixture_destroy(fixture),"unpublish parent/partition devices after their requests and handles are released");
		free(fixture);
	}
	efi_block_filesystem_tests();
	selftest_watchdog_disarm();
	if(background){
		(void)efi_provider_discovery_start(background);
		efi_domain_unref(background);
	}
	log_info("EFI block self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_block,"efi-block","EFI media protocol self test",efi_block_selftest,SELFTEST_DEFAULT);
