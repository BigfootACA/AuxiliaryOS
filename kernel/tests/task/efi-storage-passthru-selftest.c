/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-storage-passthru-test"
#include<kernel/fs/filesystem.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/nvme.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<string.h>
#include"../../uefi/providers/block/block-private.h"
#include"../../uefi/execution/execution-private.h"

static void release_domain(void*data){
	efi_domain_unref(data);
}

static bool storage_passthru_devices_present(void){
	size_t written=0,total=0;
	if(blk_registry_snapshot(NULL,0,&written,&total)||!total)return false;
	blk_disk_record*records=calloc(total,sizeof(*records));
	if(!records)return false;
	if(blk_registry_snapshot(records,total,&written,&total)||written<total){
		free(records);
		return false;
	}
	bool scsi_found=false,nvme_found=false;
	for(size_t i=0;i<written&&(!scsi_found||!nvme_found);i++){
		if(records[i].parent_id)continue;
		gendisk*disk=blk_disk_get_by_id(records[i].id);
		if(!disk)continue;
		scsi_device*scsi=scsi_disk_device(disk);
		if(scsi&&scsi->host&&scsi->host->template&&
			scsi->host->template->supports_readonly_passthru)scsi_found=true;
		if(nvme_disk_version(disk))nvme_found=true;
		blk_disk_put(disk);
	}
	free(records);
	return scsi_found&&nvme_found;
}

static bool storage_passthru_kernel_reads(void){
	size_t written=0,total=0;
	if(blk_registry_snapshot(NULL,0,&written,&total)||!total)return false;
	blk_disk_record*records=calloc(total,sizeof(*records));
	if(!records)return false;
	if(blk_registry_snapshot(records,total,&written,&total)||written<total){
		free(records);
		return false;
	}
	bool scsi_read=false,nvme_read=false,valid=true;
	for(size_t i=0;i<written&&(!scsi_read||!nvme_read);i++){
		if(records[i].parent_id)continue;
		gendisk*disk=blk_disk_get_by_id(records[i].id);
		if(!disk)continue;
		scsi_device*scsi_device=scsi_disk_device(disk);
		bool scsi=scsi_device&&scsi_device->host&&scsi_device->host->template&&
			scsi_device->host->template->supports_readonly_passthru;
		bool nvme=nvme_disk_version(disk)!=0;
		if((scsi&&!scsi_read)||(nvme&&!nvme_read)){
			size_t bytes=disk->logical_block_size;
			void*buffer=bytes&&bytes<=128U*1024U?malloc(bytes):NULL;
			if(!buffer||blk_read(disk,0,buffer,bytes))valid=false;
			free(buffer);
			if(scsi)scsi_read=true;
			if(nvme)nvme_read=true;
		}
		blk_disk_put(disk);
		if(!valid)break;
	}
	free(records);
	return valid&&scsi_read&&nvme_read;
}

static bool storage_timeout_policy_valid(void){
	return efi_block_timeout_ms(1,5000,30000)==5000&&
		efi_block_timeout_ms(50000000ULL,5000,30000)==5000&&
		efi_block_timeout_ms(60000000ULL,5000,30000)==6000&&
		efi_block_timeout_ms(0,5000,30000)==30000&&
		efi_block_timeout_ms(UINT64_MAX,5000,30000)==30000&&
		efi_block_timeout_ms(1,30000,5000)==0;
}

static bool storage_scsi_status_policy_valid(void){
	efi_ext_scsi_request_packet packet={0};
	packet.in_transfer_length=512;
	if(efi_scsi_passthru_result(0,SCSI_STATUS_GOOD,36,&packet)!=EFI_SUCCESS||
		packet.in_transfer_length!=36||packet.target_status!=SCSI_STATUS_GOOD||
		packet.host_adapter_status)return false;
	packet.in_transfer_length=512;
	if(efi_scsi_passthru_result(EIO,SCSI_STATUS_CHECK_CONDITION,0,&packet)!=EFI_SUCCESS||
		packet.in_transfer_length||packet.target_status!=SCSI_STATUS_CHECK_CONDITION||
		packet.host_adapter_status)return false;
	packet.in_transfer_length=512;
	if(efi_scsi_passthru_result(EIO,SCSI_STATUS_GOOD,0,&packet)!=EFI_DEVICE_ERROR||
		packet.in_transfer_length||packet.target_status!=SCSI_STATUS_GOOD||
		!packet.host_adapter_status)return false;
	packet.in_transfer_length=512;
	if(efi_scsi_passthru_result(EFAULT,SCSI_STATUS_GOOD,0,&packet)!=EFI_INVALID_PARAMETER||
		packet.in_transfer_length)return false;
	packet.in_transfer_length=512;
	if(efi_scsi_passthru_result(ENODEV,SCSI_STATUS_GOOD,0,&packet)!=EFI_NO_MEDIA||
		packet.in_transfer_length)return false;
	packet.in_transfer_length=512;
	if(efi_scsi_passthru_result(ETIMEDOUT,SCSI_STATUS_GOOD,0,&packet)!=EFI_TIMEOUT||
		packet.in_transfer_length)return false;
	return true;
}

static bool reappear_passthru(efi_domain*domain,efi_block_interface type,const efi_guid*guid){
	efi_block_state*state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	efi_block_device*selected=NULL;
	uintn_t handle=0,interface=0;
	if(!state)return false;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_block_device,node);
		bool capable=type==EFI_MEDIA_SCSI_PASS_THRU?device->scsi_passthru:device->nvme_passthru;
		if(!capable||!device->present)continue;
		selected=device;
		device->present=false;
		device->seen=false;
		handle=device->backing;
		state->generation=0;
		break;
	}
	mutex_unlock(&state->devices_lock);
	if(!selected)return false;
	efi_protocol_remove_handle(domain,handle);
	if(efi_providers_refresh(domain))return false;
	mutex_lock_uninterruptible(&state->devices_lock);
	bool present=selected->present;
	mutex_unlock(&state->devices_lock);
	return present&&efi_protocol_lookup(domain,handle,guid,&interface)==EFI_SUCCESS&&interface;
}

static int efi_storage_passthru_selftest(void){
	if(!storage_scsi_status_policy_valid()){
		log_error("FAIL: SCSI pass-through failure status mapping");
		log_info("EFI storage pass-through self test done: 0 passed, 1 failed");
		return EIO;
	}
	if(!storage_timeout_policy_valid()){
		log_error("FAIL: EFI timeout cannot reduce a storage driver's default deadline");
		log_info("EFI storage pass-through self test done: 0 passed, 1 failed");
		return EIO;
	}
	if(!storage_passthru_devices_present()){
		log_info("EFI storage pass-through self test skipped: no supported devices");
		return ENODEV;
	}
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!domain)return ENOMEM;
	if(efi_execution_tables_create(domain))goto fail;
	if(!reappear_passthru(domain,EFI_MEDIA_SCSI_PASS_THRU,&gEfiExtScsiPassThruProtocolGuid)||
		!reappear_passthru(domain,EFI_MEDIA_NVM_EXPRESS_PASS_THRU,&gEfiNvmExpressPassThruProtocolGuid)){
		(void)efi_domain_terminate(domain);
		efi_domain_unref(domain);
		log_error("FAIL: EFI storage pass-through handle did not reappear");
		log_info("EFI storage pass-through self test done: 0 passed, 1 failed");
		return EIO;
	}
	char*argv[]={"/efi/storage-passthru-probe.efi",NULL};
	task*child=user_task_create_format_args(
		"efi-storage-passthru",argv[0],argv,NULL,"efi-arm64",efi_domain_ref(domain),release_domain
	);
	if(!child)goto fail;
	task*pin=task_get(child);
	int code=-1;
	int r=task_start(child);
	if(r)user_task_discard(child);
	else r=task_join(child,&code);
	bool success=!r&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS;
	task_put(pin);
	if(success&&!storage_passthru_kernel_reads()){
		log_error("FAIL: kernel SCSI or NVMe I/O after EFI pass-through timeout probe");
		success=false;
	}
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
	if(!success){
		log_error("FAIL: QEMU SCSI INQUIRY and NVMe Identify fixture failed");
		log_info("EFI storage pass-through self test done: 0 passed, 1 failed");
		return EIO;
	}
	log_info("EFI storage pass-through self test done: 1 passed, 0 failed");
	return 0;
fail:
	(void)efi_domain_terminate(domain);
	efi_domain_unref(domain);
	log_error("FAIL: create EFI storage pass-through Runtime");
	log_info("EFI storage pass-through self test done: 0 passed, 1 failed");
	return EIO;
}

REGISTER_DRIVER_SELFTEST(
	efi_storage_passthru,"efi-storage-passthru","EFI storage pass-through self test",
	efi_storage_passthru_selftest,SELFTEST_DEFAULT|SELFTEST_ALLOW_ENODEV
);
