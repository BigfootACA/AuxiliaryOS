/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-private.h"
#include"../boot-media.h"
#include<kernel/storage/nvme.h>

#define EFI_SCSI_MAX_TRANSFER (128U*1024U)

static bool guest_range(efi_domain*domain,uintn_t address,size_t size,uint32_t permissions){
	return address&&efi_provider_user_range(domain->mm,address,size,permissions);
}

static efi_status copy_in(efi_domain*domain,void*output,uintn_t address,size_t size){
	if(!size)return EFI_SUCCESS;
	if(!guest_range(domain,address,size,VM_READ)||mm_copy_from_user(domain->mm,output,address,size))
		return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status copy_out(efi_domain*domain,uintn_t address,const void*input,size_t size){
	if(!size)return EFI_SUCCESS;
	if(!guest_range(domain,address,size,VM_WRITE)||mm_copy_to_user(domain->mm,address,input,size))
		return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_block_device*find_device(
	efi_domain*domain,efi_block_state*state,uintn_t interface,efi_block_interface type,
	efi_status*status
){
	mutex_lock_uninterruptible(&state->devices_lock);
	efi_block_device*device=efi_block_find(state,interface,type);
	mutex_unlock(&state->devices_lock);
	if(!device){
		*status=EFI_INVALID_PARAMETER;
		return NULL;
	}
	if(!device->present||!efi_event_live(domain)){
		*status=EFI_NO_MEDIA;
		return NULL;
	}
	if(!efi_media_id_permitted(domain,device->id,PERM_READ|PERM_WRITE)){
		*status=EFI_ACCESS_DENIED;
		return NULL;
	}
	return device;
}

static bool scsi_target_matches(const uint8_t*target,const scsi_device*device){
	uint16_t id=(uint16_t)target[0]|(uint16_t)target[1]<<8;
	if(id!=device->target)return false;
	for(size_t i=2;i<EFI_EXT_SCSI_TARGET_BYTES;i++)if(target[i])return false;
	return true;
}

static void scsi_target_set(uint8_t*target,unsigned id){
	memzero(target,EFI_EXT_SCSI_TARGET_BYTES);
	target[0]=(uint8_t)id;
	target[1]=(uint8_t)(id>>8);
}

static efi_status scsi_get_next_target_lun(
	efi_domain*domain,efi_block_device*device,uint64_t target_pointer,uint64_t lun_pointer
){
	uintn_t target_address=0;
	uint8_t target[EFI_EXT_SCSI_TARGET_BYTES];
	uint64_t lun=UINT64_MAX;
	efi_status status;
	if(!guest_range(domain,target_pointer,sizeof(target_address),VM_READ|VM_WRITE)||
		!guest_range(domain,lun_pointer,sizeof(lun),VM_READ|VM_WRITE))return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&target_address,target_pointer,sizeof(target_address))||
		!guest_range(domain,target_address,sizeof(target),VM_READ|VM_WRITE)||
		mm_copy_from_user(domain->mm,target,target_address,sizeof(target))||
		mm_copy_from_user(domain->mm,&lun,lun_pointer,sizeof(lun)))return EFI_INVALID_PARAMETER;
	gendisk*disk=blk_disk_get_by_id(device->id);
	if(!disk)return EFI_NO_MEDIA;
	scsi_device*scsi=scsi_disk_device(disk);
	if(!scsi||!scsi->host||!scsi->host->template||
		!scsi->host->template->supports_readonly_passthru){
		blk_disk_put(disk);
		return EFI_UNSUPPORTED;
	}
	bool first=true;
	for(size_t i=0;i<sizeof(target);i++)if(target[i]!=0xff){first=false;break;}
	if(!first){
		bool same=scsi_target_matches(target,scsi)&&lun==scsi->lun;
		blk_disk_put(disk);
		return same?EFI_NOT_FOUND:EFI_INVALID_PARAMETER;
	}
	scsi_target_set(target,scsi->target);
	lun=scsi->lun;
	status=copy_out(domain,target_address,target,sizeof(target));
	if(status==EFI_SUCCESS)status=copy_out(domain,lun_pointer,&lun,sizeof(lun));
	blk_disk_put(disk);
	return status;
}

static efi_status scsi_build_device_path(
	efi_domain*domain,efi_block_device*device,const uint8_t*target,uint64_t lun,uint64_t output
){
	gendisk*disk=blk_disk_get_by_id(device->id);
	if(!disk)return EFI_NO_MEDIA;
	scsi_device*scsi=scsi_disk_device(disk);
	bool valid=scsi&&scsi->host&&scsi->host->template&&
		scsi->host->template->supports_readonly_passthru&&
		scsi_target_matches(target,scsi)&&lun==scsi->lun;
	blk_disk_put(disk);
	if(!valid)return EFI_NOT_FOUND;
	if(!guest_range(domain,output,sizeof(uintn_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	scsi_device_path path={
		.header={MESSAGING_DEVICE_PATH,MSG_SCSI_DP,sizeof(scsi_device_path)},
		.pun=(uint16_t)target[0]|(uint16_t)target[1]<<8,
		.lun=(uint16_t)lun,
	};
	uintn_t address=0;
	efi_status status=efi_domain_allocate_pool(domain,efi_bs_data,sizeof(path),&address);
	if(status!=EFI_SUCCESS)return status;
	if((status=copy_out(domain,address,&path,sizeof(path)))!=EFI_SUCCESS){
		efi_domain_free_pool(domain,address);
		return status;
	}
	return copy_out(domain,output,&address,sizeof(address));
}

static efi_status scsi_get_target_lun(
	efi_domain*domain,efi_block_device*device,uint64_t path_address,
	uint64_t target_pointer,uint64_t lun_pointer
){
	scsi_device_path path;
	uintn_t target_address=0;
	uint64_t lun;
	if(!guest_range(domain,path_address,sizeof(path),VM_READ)||
		mm_copy_from_user(domain->mm,&path,path_address,sizeof(path)))return EFI_INVALID_PARAMETER;
	if(path.header.type!=MESSAGING_DEVICE_PATH||path.header.sub_type!=MSG_SCSI_DP||
		path.header.length!=sizeof(path))return EFI_UNSUPPORTED;
	if(!guest_range(domain,target_pointer,sizeof(target_address),VM_READ|VM_WRITE)||
		!guest_range(domain,lun_pointer,sizeof(lun),VM_WRITE)||
		mm_copy_from_user(domain->mm,&target_address,target_pointer,sizeof(target_address))||
		!guest_range(domain,target_address,EFI_EXT_SCSI_TARGET_BYTES,VM_WRITE))return EFI_INVALID_PARAMETER;
	gendisk*disk=blk_disk_get_by_id(device->id);
	if(!disk)return EFI_NO_MEDIA;
	scsi_device*scsi=scsi_disk_device(disk);
	if(!scsi||scsi->target!=path.pun||scsi->lun!=path.lun){
		blk_disk_put(disk);
		return EFI_NOT_FOUND;
	}
	uint8_t target[EFI_EXT_SCSI_TARGET_BYTES];
	scsi_target_set(target,scsi->target);
	lun=scsi->lun;
	efi_status status=copy_out(domain,target_address,target,sizeof(target));
	if(status==EFI_SUCCESS)status=copy_out(domain,lun_pointer,&lun,sizeof(lun));
	blk_disk_put(disk);
	return status;
}

static efi_status scsi_pass_thru(
	efi_domain*domain,efi_block_device*device,uint64_t target_address,
	uint64_t lun,uint64_t packet_address,uint64_t event
){
	efi_ext_scsi_request_packet packet;
	uint8_t target[EFI_EXT_SCSI_TARGET_BYTES],cdb[SCSI_MAX_CDB_SIZE];
	uint8_t sense[SCSI_SENSE_SIZE]={0};
	void*buffer=NULL;
	uint64_t lba=0;
	uint32_t blocks=0;
	size_t transfer;
	unsigned direction;
	uint8_t sense_capacity;
	uint32_t timeout_ms;
	efi_status status;
	scsi_result completion={0};
	int r;
	(void)event;
	if(!guest_range(domain,target_address,sizeof(target),VM_READ)||
		!guest_range(domain,packet_address,sizeof(packet),VM_READ|VM_WRITE)||
		mm_copy_from_user(domain->mm,target,target_address,sizeof(target))||
		mm_copy_from_user(domain->mm,&packet,packet_address,sizeof(packet)))return EFI_INVALID_PARAMETER;
	if(packet.cdb_length==0||packet.cdb_length>SCSI_MAX_CDB_SIZE||
		packet.data_direction>EFI_EXT_SCSI_DATA_DIRECTION_BIDIRECTIONAL)
		return EFI_INVALID_PARAMETER;
	sense_capacity=packet.sense_data_length;
	if(!packet.cdb)return EFI_INVALID_PARAMETER;
	if((status=copy_in(domain,cdb,(uintn_t)packet.cdb,packet.cdb_length))!=EFI_SUCCESS)return status;
	if(scsi_readonly_is_write_opcode(cdb[0]))return EFI_WRITE_PROTECTED;
	if(packet.in_transfer_length>EFI_SCSI_MAX_TRANSFER){
		packet.in_transfer_length=EFI_SCSI_MAX_TRANSFER;
		if(mm_copy_to_user(domain->mm,packet_address,&packet,sizeof(packet)))
			return EFI_INVALID_PARAMETER;
		return EFI_BAD_BUFFER_SIZE;
	}
	transfer=packet.in_transfer_length;
	direction=packet.data_direction==EFI_EXT_SCSI_DATA_DIRECTION_WRITE?SCSI_DATA_TO_DEVICE:
		packet.data_direction==EFI_EXT_SCSI_DATA_DIRECTION_BIDIRECTIONAL?3U:
		transfer?SCSI_DATA_FROM_DEVICE:SCSI_DATA_NONE;
	if((transfer&&!packet.in_data_buffer)||
		(transfer&&!guest_range(domain,(uintn_t)packet.in_data_buffer,transfer,VM_WRITE))||
		(packet.sense_data_length&&(!packet.sense_data||
			!guest_range(domain,(uintn_t)packet.sense_data,packet.sense_data_length,VM_WRITE))))
		return EFI_INVALID_PARAMETER;
	gendisk*disk=blk_disk_get_by_id(device->id);
	if(!disk)return EFI_NO_MEDIA;
	scsi_device*scsi=scsi_disk_device(disk);
	if(!scsi||!scsi->host||!scsi->host->template||
		!scsi->host->template->supports_readonly_passthru){
		blk_disk_put(disk);
		return EFI_UNSUPPORTED;
	}
	timeout_ms=efi_block_timeout_ms(
		packet.timeout,scsi->host->template->timeout_ms,
		scsi->host->template->timeout_max_ms
	);
	if(!timeout_ms){
		blk_disk_put(disk);
		return EFI_UNSUPPORTED;
	}
	if(!scsi_target_matches(target,scsi)||lun!=scsi->lun){
		blk_disk_put(disk);
		return EFI_INVALID_PARAMETER;
	}
	r=scsi_readonly_validate(
		cdb,packet.cdb_length,direction,
		transfer,scsi->sector_size,&lba,&blocks
	);
	if(r){
		blk_disk_put(disk);
		if(r==EROFS)return EFI_WRITE_PROTECTED;
		if(r==ENOTSUP)return EFI_UNSUPPORTED;
		return EFI_INVALID_PARAMETER;
	}
	if(packet.out_transfer_length||packet.out_data_buffer){
		blk_disk_put(disk);
		return EFI_INVALID_PARAMETER;
	}
	if(blocks&&(lba>scsi->logical_blocks||blocks>scsi->logical_blocks-lba)){
		blk_disk_put(disk);
		return EFI_INVALID_PARAMETER;
	}
	if(transfer&&!(buffer=zalloc(transfer))){
		blk_disk_put(disk);
		return EFI_OUT_OF_RESOURCES;
	}
	packet.host_adapter_status=0;
	packet.target_status=SCSI_STATUS_GOOD;
	packet.sense_data_length=0;
	r=scsi_execute_timeout_result(
		scsi,cdb,packet.cdb_length,transfer?SCSI_DATA_FROM_DEVICE:SCSI_DATA_NONE,
		buffer,transfer,sense,timeout_ms,true,&completion
	);
	if(!r&&transfer){
		size_t actual=MIN(completion.transferred,transfer);
		if(copy_out(domain,(uintn_t)packet.in_data_buffer,buffer,actual)!=EFI_SUCCESS)
			r=EFAULT;
		else transfer=actual;
	}
	status=efi_scsi_passthru_result(r,completion.status,transfer,&packet);
	if((!r||(r==EIO&&completion.status==SCSI_STATUS_CHECK_CONDITION))&&
		sense_capacity&&packet.sense_data&&completion.sense_len){
		size_t sense_length=MIN(sense_capacity,MIN(completion.sense_len,sizeof(sense)));
		if(sense_length&&!copy_out(domain,(uintn_t)packet.sense_data,sense,sense_length))
			packet.sense_data_length=(uint8_t)sense_length;
	}
	blk_disk_put(disk);
	free(buffer);
	if(mm_copy_to_user(domain->mm,packet_address,&packet,sizeof(packet)))return EFI_INVALID_PARAMETER;
	return status;
}

static efi_status scsi_target_from_guest(
	efi_domain*domain,uint64_t address,uint8_t target[EFI_EXT_SCSI_TARGET_BYTES]
){
	return copy_in(domain,target,address,EFI_EXT_SCSI_TARGET_BYTES);
}

static efi_status scsi_next_target(efi_domain*domain,efi_block_device*device,uint64_t target_pointer){
	uintn_t target_address;
	uint8_t target[EFI_EXT_SCSI_TARGET_BYTES];
	if(!guest_range(domain,target_pointer,sizeof(target_address),VM_READ|VM_WRITE)||
		mm_copy_from_user(domain->mm,&target_address,target_pointer,sizeof(target_address))||
		scsi_target_from_guest(domain,target_address,target)!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	bool first=true;
	for(size_t i=0;i<sizeof(target);i++)if(target[i]!=0xff){first=false;break;}
	if(!first)return EFI_NOT_FOUND;
	gendisk*disk=blk_disk_get_by_id(device->id);
	if(!disk)return EFI_NO_MEDIA;
	scsi_device*scsi=scsi_disk_device(disk);
	if(!scsi){blk_disk_put(disk);return EFI_NO_MEDIA;}
	scsi_target_set(target,scsi->target);
	blk_disk_put(disk);
	return copy_out(domain,target_address,target,sizeof(target));
}

static efi_status nvme_get_next_namespace(
	efi_domain*domain,efi_block_device*device,uint64_t namespace_address
){
	uint32_t nsid;
	if(!guest_range(domain,namespace_address,sizeof(nsid),VM_READ|VM_WRITE)||
		mm_copy_from_user(domain->mm,&nsid,namespace_address,sizeof(nsid)))return EFI_INVALID_PARAMETER;
	uint32_t current=device->record.identity.namespace_id;
	if(nsid==UINT32_MAX)nsid=current;
	else if(nsid!=current)return EFI_INVALID_PARAMETER;
	else return EFI_NOT_FOUND;
	return copy_out(domain,namespace_address,&nsid,sizeof(nsid));
}

static efi_status nvme_build_device_path(
	efi_domain*domain,efi_block_device*device,uint32_t nsid,uint64_t output
){
	if(nsid!=device->record.identity.namespace_id)return EFI_NOT_FOUND;
	if(!guest_range(domain,output,sizeof(uintn_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	nvme_namespace_device_path path={
		.header={MESSAGING_DEVICE_PATH,MSG_NVME_NAMESPACE_DP,sizeof(nvme_namespace_device_path)},
		.namespace_id=nsid,
	};
	uintn_t address=0;
	efi_status status=efi_domain_allocate_pool(domain,efi_bs_data,sizeof(path),&address);
	if(status!=EFI_SUCCESS)return status;
	if((status=copy_out(domain,address,&path,sizeof(path)))!=EFI_SUCCESS){
		efi_domain_free_pool(domain,address);
		return status;
	}
	return copy_out(domain,output,&address,sizeof(address));
}

static efi_status nvme_get_namespace(
	efi_domain*domain,efi_block_device*device,uint64_t path_address,uint64_t nsid_address
){
	nvme_namespace_device_path path;
	if(!guest_range(domain,path_address,sizeof(path),VM_READ)||
		mm_copy_from_user(domain->mm,&path,path_address,sizeof(path)))return EFI_INVALID_PARAMETER;
	if(path.header.type!=MESSAGING_DEVICE_PATH||path.header.sub_type!=MSG_NVME_NAMESPACE_DP||
		path.header.length!=sizeof(path))return EFI_UNSUPPORTED;
	if(!guest_range(domain,nsid_address,sizeof(uint32_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	if(path.namespace_id!=device->record.identity.namespace_id)return EFI_NOT_FOUND;
	return copy_out(domain,nsid_address,&path.namespace_id,sizeof(path.namespace_id));
}

static efi_status nvme_pass_thru(
	efi_domain*domain,efi_block_device*device,uint64_t nsid,uint64_t packet_address,uint64_t event
){
	efi_nvm_express_packet packet;
	efi_nvm_express_command command;
	efi_nvm_express_completion completion={0};
	uint8_t*data;
	uint32_t result[4]={0},version=0,timeout_ms;
	(void)event;
	if(!guest_range(domain,packet_address,sizeof(packet),VM_READ|VM_WRITE)||
		mm_copy_from_user(domain->mm,&packet,packet_address,sizeof(packet)))return EFI_INVALID_PARAMETER;
	if(nsid>UINT32_MAX||!packet.nvme_cmd||
		!guest_range(domain,(uintn_t)packet.nvme_cmd,sizeof(command),VM_READ)||
		mm_copy_from_user(domain->mm,&command,(uintn_t)packet.nvme_cmd,sizeof(command)))
		return EFI_INVALID_PARAMETER;
	if(packet.queue_type==EFI_NVM_EXPRESS_IO_QUEUE)
		return efi_nvme_reject_status(packet.queue_type,command.cdw0);
	if(packet.queue_type!=EFI_NVM_EXPRESS_ADMIN_QUEUE)return EFI_UNSUPPORTED;
	if(command.cdw0!=NVME_ADMIN_IDENTIFY)
		return efi_nvme_reject_status(packet.queue_type,command.cdw0);
	if(packet.metadata_buffer||packet.metadata_length||
		packet.transfer_length!=NVME_IDENTIFY_DATA_SIZE||!packet.transfer_buffer||!packet.nvme_completion)
		return EFI_INVALID_PARAMETER;
	if(!guest_range(domain,(uintn_t)packet.transfer_buffer,packet.transfer_length,VM_WRITE)||
		!guest_range(domain,(uintn_t)packet.nvme_completion,sizeof(completion),VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(command.cdw0!=NVME_ADMIN_IDENTIFY||command.flags!=EFI_NVM_EXPRESS_CDW10_VALID||
		command.reserved[0]||command.reserved[1]||command.reserved[2]||command.nsid!=nsid||
		command.cdw2||command.cdw3||command.cdw11||command.cdw12||command.cdw13||
		command.cdw14||command.cdw15)return EFI_UNSUPPORTED;
	uint8_t cns=(uint8_t)command.cdw10;
	if(command.cdw10!=cns)return EFI_UNSUPPORTED;
	timeout_ms=efi_block_timeout_ms(
		packet.command_timeout,NVME_TIMEOUT_MS,NVME_TIMEOUT_MAX_MS
	);
	gendisk*disk=blk_disk_get_by_id(device->id);
	if(!disk)return EFI_NO_MEDIA;
	if(!(data=malloc(NVME_IDENTIFY_DATA_SIZE))){
		blk_disk_put(disk);
		return EFI_OUT_OF_RESOURCES;
	}
	int r=nvme_disk_passthru_identify(
		disk,(uint32_t)nsid,cns,data,NVME_IDENTIFY_DATA_SIZE,result,&version,timeout_ms
	);
	blk_disk_put(disk);
	if(r){
		free(data);
		return efi_block_errno(r);
	}
	completion.dw0=result[0];
	completion.dw1=result[1];
	completion.dw2=result[2];
	completion.dw3=result[3];
	efi_status status=copy_out(domain,(uintn_t)packet.transfer_buffer,data,NVME_IDENTIFY_DATA_SIZE);
	if(status==EFI_SUCCESS)status=copy_out(domain,(uintn_t)packet.nvme_completion,&completion,sizeof(completion));
	free(data);
	if(status!=EFI_SUCCESS)return status;
	packet.transfer_length=NVME_IDENTIFY_DATA_SIZE;
	return copy_out(domain,packet_address,&packet,sizeof(packet));
}

efi_status efi_block_passthru_invoke(
	efi_domain*domain,efi_block_state*state,unsigned number,const uint64_t*args
){
	if(number>=EFI_BLOCK_METHOD_COUNT)return EFI_UNSUPPORTED;
	efi_block_method method=(efi_block_method)number;
	efi_block_interface type;
	switch(method){
		case EFI_EXT_SCSI_PASS_THRU:case EFI_EXT_SCSI_GET_NEXT_TARGET_LUN:
		case EFI_EXT_SCSI_BUILD_DEVICE_PATH:case EFI_EXT_SCSI_GET_TARGET_LUN:
		case EFI_EXT_SCSI_RESET_CHANNEL:case EFI_EXT_SCSI_RESET_TARGET_LUN:
		case EFI_EXT_SCSI_GET_NEXT_TARGET:type=EFI_MEDIA_SCSI_PASS_THRU;break;
		default:type=EFI_MEDIA_NVM_EXPRESS_PASS_THRU;break;
	}
	efi_status status=EFI_SUCCESS;
	efi_block_device*device=find_device(domain,state,args[0],type,&status);
	if(!device)return status;
	switch(method){
		case EFI_EXT_SCSI_PASS_THRU:
			return scsi_pass_thru(domain,device,args[1],args[2],args[3],args[4]);
		case EFI_EXT_SCSI_GET_NEXT_TARGET_LUN:
			return scsi_get_next_target_lun(domain,device,args[1],args[2]);
		case EFI_EXT_SCSI_BUILD_DEVICE_PATH:{
			uint8_t target[EFI_EXT_SCSI_TARGET_BYTES];
			status=scsi_target_from_guest(domain,args[1],target);
			return status==EFI_SUCCESS?scsi_build_device_path(domain,device,target,args[2],args[3]):status;
		}
		case EFI_EXT_SCSI_GET_TARGET_LUN:
			return scsi_get_target_lun(domain,device,args[1],args[2],args[3]);
		case EFI_EXT_SCSI_RESET_CHANNEL:case EFI_EXT_SCSI_RESET_TARGET_LUN:
			return EFI_UNSUPPORTED;
		case EFI_EXT_SCSI_GET_NEXT_TARGET:
			return scsi_next_target(domain,device,args[1]);
		case EFI_NVM_EXPRESS_PASS_THRU:
			return nvme_pass_thru(domain,device,args[1],args[2],args[3]);
		case EFI_NVM_EXPRESS_GET_NEXT_NAMESPACE:
			return nvme_get_next_namespace(domain,device,args[1]);
		case EFI_NVM_EXPRESS_BUILD_DEVICE_PATH:
			return nvme_build_device_path(domain,device,(uint32_t)args[1],args[2]);
		case EFI_NVM_EXPRESS_GET_NAMESPACE:
			return nvme_get_namespace(domain,device,args[1],args[2]);
		default:return EFI_UNSUPPORTED;
	}
}
