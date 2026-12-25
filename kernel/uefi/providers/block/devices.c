/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-private.h"
#include"../boot-media.h"

static efi_block_device*find_id(efi_block_state*state,uint64_t id){
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_block_device,node);
		if(device->id==id)return device;
	}
	return NULL;
}

efi_block_device*efi_block_find(efi_block_state*state,uintn_t interface,efi_block_interface type){
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_block_device,node);
		if(efi_block_address(device,type)!=interface)continue;
		if(type==EFI_MEDIA_SCSI_PASS_THRU&&!device->scsi_passthru)continue;
		if(type==EFI_MEDIA_NVM_EXPRESS_PASS_THRU&&!device->nvme_passthru)continue;
		return device;
	}
	return NULL;
}

void efi_block_media_update(efi_domain*domain,efi_block_device*device,gendisk*disk,const blk_disk_record*record){
	efi_block_backing*backing=(void*)mm_phys_to_virt(device->backing);
	if(device->record.generation&&device->record.generation!=record->generation){
		if(!++device->media_id)device->media_id=1;
	}
	device->record=*record;
	efi_block_io_media media={
		.media_id=device->media_id,
		.removable_media=record->removable,
		.media_present=record->media_present,
		.logical_partition=record->parent_id!=0,
		.read_only=blk_raw_write_protected(disk)||!efi_media_permitted(domain,disk,PERM_WRITE),
		.write_caching=record->write_caching,
		.block_size=record->logical_block_size,
		.io_align=record->io_align?:1,
	};
	uint64_t ratio=record->logical_block_size/BLOCK_SECTOR_SIZE;
	if(record->media_present&&ratio&&record->capacity>=ratio)media.last_block=record->capacity/ratio-1;
	if(!record->parent_id&&(record->capabilities&BLK_DISK_CAP_PHYSICAL_GEOMETRY)){
		if(record->physical_block_size>=record->logical_block_size)
			media.logical_blocks_per_physical_block=record->physical_block_size/record->logical_block_size;
		if(record->alignment_offset&&record->physical_block_size){
			unsigned offset=record->alignment_offset%record->physical_block_size;
			if(offset)media.lowest_aligned_lba=(record->physical_block_size-offset)/record->logical_block_size;
		}
		if(record->optimal_io_size&&record->optimal_io_size%record->logical_block_size==0)
			media.optimal_transfer_length_granularity=record->optimal_io_size/record->logical_block_size;
	}
	backing->media=media;
}

static void initialize_interfaces(
	efi_block_state*state,efi_block_device*device,gendisk*disk
){
	efi_block_backing*backing=(void*)mm_phys_to_virt(device->backing);
	uintn_t media=device->backing+offsetof(efi_block_backing,media);
	backing->block.revision=EFI_BLOCK_IO_PROTOCOL_REVISION3;
	backing->block.media=(void*)media;
	backing->block.reset=(void*)efi_block_stub(state,EFI_BLOCK_RESET);
	backing->block.read_blocks=(void*)efi_block_stub(state,EFI_BLOCK_READ);
	backing->block.write_blocks=(void*)efi_block_stub(state,EFI_BLOCK_WRITE);
	backing->block.flush_blocks=(void*)efi_block_stub(state,EFI_BLOCK_FLUSH);
	backing->block2.media=(void*)media;
	backing->block2.reset=(void*)efi_block_stub(state,EFI_BLOCK_RESET_EX);
	backing->block2.read_blocks_ex=(void*)efi_block_stub(state,EFI_BLOCK_READ_EX);
	backing->block2.write_blocks_ex=(void*)efi_block_stub(state,EFI_BLOCK_WRITE_EX);
	backing->block2.flush_blocks_ex=(void*)efi_block_stub(state,EFI_BLOCK_FLUSH_EX);
	backing->disk.revision=EFI_DISK_IO_PROTOCOL_REVISION1;
	backing->disk.read_disk=(void*)efi_block_stub(state,EFI_DISK_READ);
	backing->disk.write_disk=(void*)efi_block_stub(state,EFI_DISK_WRITE);
	backing->disk2.revision=EFI_DISK_IO2_PROTOCOL_REVISION;
	backing->disk2.cancel=(void*)efi_block_stub(state,EFI_DISK_CANCEL);
	backing->disk2.read_disk_ex=(void*)efi_block_stub(state,EFI_DISK_READ_EX);
	backing->disk2.write_disk_ex=(void*)efi_block_stub(state,EFI_DISK_WRITE_EX);
	backing->disk2.flush_disk_ex=(void*)efi_block_stub(state,EFI_DISK_FLUSH_EX);
	if(device->scsi_passthru){
		backing->scsi_mode=(efi_ext_scsi_pass_thru_mode){
			.adapter_id=0,.attributes=EFI_EXT_SCSI_ATTRIBUTES_PHYSICAL,.io_align=1,
		};
		backing->scsi=(efi_ext_scsi_pass_thru){
			.mode=(void*)(device->backing+offsetof(efi_block_backing,scsi_mode)),
			.pass_thru=(void*)efi_block_stub(state,EFI_EXT_SCSI_PASS_THRU),
			.get_next_target_lun=(void*)efi_block_stub(state,EFI_EXT_SCSI_GET_NEXT_TARGET_LUN),
			.build_device_path=(void*)efi_block_stub(state,EFI_EXT_SCSI_BUILD_DEVICE_PATH),
			.get_target_lun=(void*)efi_block_stub(state,EFI_EXT_SCSI_GET_TARGET_LUN),
			.reset_channel=(void*)efi_block_stub(state,EFI_EXT_SCSI_RESET_CHANNEL),
			.reset_target_lun=(void*)efi_block_stub(state,EFI_EXT_SCSI_RESET_TARGET_LUN),
			.get_next_target=(void*)efi_block_stub(state,EFI_EXT_SCSI_GET_NEXT_TARGET),
		};
	}else if(device->nvme_passthru){
		backing->nvme_mode=(efi_nvm_express_mode){
			.attributes=EFI_NVM_EXPRESS_ATTRIBUTES_PHYSICAL|EFI_NVM_EXPRESS_ATTRIBUTES_CMD_SET_NVM,
			.io_align=1,.nvme_version=nvme_disk_version(disk),
		};
		backing->nvme=(efi_nvm_express_pass_thru){
			.mode=(void*)(device->backing+offsetof(efi_block_backing,nvme_mode)),
			.pass_thru=(void*)efi_block_stub(state,EFI_NVM_EXPRESS_PASS_THRU),
			.get_next_namespace=(void*)efi_block_stub(state,EFI_NVM_EXPRESS_GET_NEXT_NAMESPACE),
			.build_device_path=(void*)efi_block_stub(state,EFI_NVM_EXPRESS_BUILD_DEVICE_PATH),
			.get_namespace=(void*)efi_block_stub(state,EFI_NVM_EXPRESS_GET_NAMESPACE),
		};
	}
}

static efi_status install_device_handle(efi_domain*domain,efi_block_device*device){
	efi_protocol_binding pairs[8]={
		{gEfiBlockIoProtocolGuid,efi_block_address(device,EFI_MEDIA_BLOCK)},
		{gEfiBlockIo2ProtocolGuid,efi_block_address(device,EFI_MEDIA_BLOCK2)},
		{gEfiDiskIoProtocolGuid,efi_block_address(device,EFI_MEDIA_DISK)},
		{gEfiDiskIo2ProtocolGuid,efi_block_address(device,EFI_MEDIA_DISK2)},
		{gEfiDevicePathProtocolGuid,device->backing+offsetof(efi_block_backing,path)},
		{gEfiPartitionInfoProtocolGuid,device->backing+offsetof(efi_block_backing,partition)},
	};
	size_t pair_count=device->record.parent_id?6U:5U;
	if(device->scsi_passthru)
		pairs[pair_count++]=(efi_protocol_binding){
			gEfiExtScsiPassThruProtocolGuid,efi_block_address(device,EFI_MEDIA_SCSI_PASS_THRU),
		};
	else if(device->nvme_passthru)
		pairs[pair_count++]=(efi_protocol_binding){
			gEfiNvmExpressPassThruProtocolGuid,efi_block_address(device,EFI_MEDIA_NVM_EXPRESS_PASS_THRU),
		};
	uintn_t handle=device->backing;
	return efi_protocol_install_many(domain,&handle,pairs,pair_count,false,true,NULL,NULL);
}

static int publish_device(efi_domain*domain,efi_block_state*state,gendisk*disk,const blk_disk_record*record){
	if(state->device_count>=EFI_BLOCK_DEVICE_LIMIT)return ENOSPC;
	efi_block_device*parent=record->parent_id?find_id(state,record->parent_id):NULL;
	if(record->parent_id&&(!parent||!parent->present))return EAGAIN;
	efi_block_device*device=zalloc(sizeof(*device));
	if(!device)return ENOMEM;
	device->id=record->id;
	device->root_id=parent?parent->root_id:record->id;
	device->media_id=1;
	/* Commands of its own to the device take more than reading the disk. */
	bool commands=!parent&&efi_media_permitted(domain,disk,PERM_READ|PERM_WRITE);
	if(commands&&record->identity.scsi_valid){
		scsi_device*scsi=scsi_disk_device(disk);
		device->scsi_passthru=scsi&&scsi->host&&scsi->host->template&&
			scsi->host->template->supports_readonly_passthru;
	}
	if(commands)device->nvme_passthru=nvme_disk_version(disk)!=0;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&device->backing);
	if(status!=EFI_SUCCESS){
		free(device);
		return ENOMEM;
	}
	initialize_interfaces(state,device,disk);
	efi_block_media_update(domain,device,disk,record);
	int r=efi_block_device_path(device,parent);
	if(r)goto fail;
	efi_block_partition_info(device);
	status=install_device_handle(domain,device);
	if(status!=EFI_SUCCESS){
		r=status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
		goto fail;
	}
	device->present=device->seen=true;
	list_obj_add(&state->devices,&device->node);
	state->device_count++;
	return 0;
fail:
	(void)efi_domain_free_owned(domain,device->backing,1);
	free(device);
	return r;
}

static int refresh_devices(efi_domain*domain,void*data,efi_provider_refresh_kind kind){
	if(domain->handoff==EFI_HANDOFF_VM&&!domain->vm_boot_disk)return 0;
	(void)kind;
	efi_block_state*state=data;
	uint64_t generation=blk_registry_generation();
	spinlock_lock(&state->queue_lock);
	if(efi_event_live(domain)&&!state->worker_present&&!state->worker_starting)state->stopping=false;
	spinlock_unlock(&state->queue_lock);
	if(generation==state->generation)return 0;
	size_t written=0,total=0;
	int r=efi_media_snapshot(domain,NULL,0,&written,&total);
	if(r)return r;
	if(total>EFI_BLOCK_DEVICE_LIMIT)return ENOSPC;
	blk_disk_record*records=total?calloc(total,sizeof(*records)):NULL;
	if(total&&!records)return ENOMEM;
	r=efi_media_snapshot(domain,records,total,&written,&total);
	if(r||written!=total){
		free(records);
		return r?:EAGAIN;
	}
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_block_device,node);
		device->seen=false;
	}
	/* Parent handles are published first, independently of registry insertion order. */
	for(size_t remaining=written;remaining;){
		bool progress=false;
		for(size_t i=0;i<written;i++){
			if(!records[i].id)continue;
			efi_block_device*device=find_id(state,records[i].id);
			gendisk*disk=blk_disk_get_by_id(records[i].id);
			if(!disk){
				records[i].id=0;
				remaining--;
				progress=true;
				continue;
			}
			/* A partition's path starts with its disk, which has to be there too. */
			if(!efi_media_permitted(domain,disk,PERM_READ)||
				(disk->parent&&!efi_media_permitted(domain,disk->parent,PERM_READ))){
				blk_disk_put(disk);
				records[i].id=0;
				remaining--;
				progress=true;
				continue;
			}
			if(device){
				efi_block_media_update(domain,device,disk,&records[i]);
				if(!device->present){
					efi_status status=install_device_handle(domain,device);
					if(status!=EFI_SUCCESS){
						r=status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
						blk_disk_put(disk);
						goto done;
					}
					device->present=true;
				}
				device->seen=true;
				r=0;
			}else r=publish_device(domain,state,disk,&records[i]);
			blk_disk_put(disk);
			if(r==EAGAIN)continue;
			if(r)goto done;
			records[i].id=0;
			remaining--;
			progress=true;
		}
		if(!progress){
			r=EAGAIN;
			goto done;
		}
	}
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_block_device,node);
		if(device->seen||!device->present)continue;
		device->present=false;
		efi_block_backing*backing=(void*)mm_phys_to_virt(device->backing);
		backing->media.media_present=false;
		efi_protocol_remove_handle(domain,device->backing);
	}
	state->generation=generation;
done:
	mutex_unlock(&state->devices_lock);
	free(records);
	return r;
}

static int create_block(efi_domain*domain,void**output){
	_Static_assert(sizeof(efi_block_backing)<=PAGE_SIZE,"EFI media protocol backing");
	_Static_assert(sizeof(efi_partition_info_protocol)==144,"UEFI PartitionInfo ABI");
	efi_block_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	mutex_init(&state->devices_lock,"efi-media-devices");
	mutex_init(&state->worker_start_lock,"efi-media-worker-start");
	spinlock_init(&state->queue_lock);
	state->changed=(wait_queue)wait_queue_initiator("efi-media-requests");
	if(efi_provider_stubs_create(domain,EFI_PROVIDER_BLOCK,EFI_BLOCK_METHOD_COUNT,&state->stubs)!=EFI_SUCCESS){
		free(state);
		return ENOMEM;
	}
	*output=state;
	return 0;
}

static void destroy_block(efi_domain*domain,void*data){
	efi_block_state*state=data;
	efi_block_quiesce(domain,state);
	while(state->devices){
		container_val(device,list_first(state->devices),efi_block_device,node);
		list_obj_strip(&state->devices,&device->node);
		efi_protocol_remove_handle(domain,device->backing);
		(void)efi_domain_free_owned(domain,device->backing,1);
		free(device);
	}
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static efi_status device_description(
	efi_domain*domain,void*data,efi_provider_device_kind kind,uint64_t id,uintn_t*handle,void**path,size_t*size
){
	(void)data;
	if(kind!=EFI_PROVIDER_DEVICE_BLOCK)return EFI_NOT_FOUND;
	return efi_block_device_handle(domain,id,handle,path,size);
}

static efi_status handle_disk(efi_domain*domain,void*data,uintn_t handle,uint64_t*id){
	efi_block_state*state=data;
	efi_status status=EFI_NOT_FOUND;
	(void)domain;
	mutex_lock_uninterruptible(&state->devices_lock);
	for(list*l=list_first(state->devices);l&&status==EFI_NOT_FOUND;l=list_next(l)){
		container_val(device,l,efi_block_device,node);
		if(device->backing==handle&&device->present)*id=device->id,status=EFI_SUCCESS;
	}
	mutex_unlock(&state->devices_lock);
	return status;
}

static unsigned block_argument_count(unsigned method){
	static const uint8_t counts[EFI_BLOCK_METHOD_COUNT]={
		[EFI_BLOCK_RESET]=2,
		[EFI_BLOCK_READ]=5,
		[EFI_BLOCK_WRITE]=5,
		[EFI_BLOCK_FLUSH]=1,
		[EFI_BLOCK_RESET_EX]=2,
		[EFI_BLOCK_READ_EX]=6,
		[EFI_BLOCK_WRITE_EX]=6,
		[EFI_BLOCK_FLUSH_EX]=2,
		[EFI_DISK_READ]=5,
		[EFI_DISK_WRITE]=5,
		[EFI_DISK_CANCEL]=1,
		[EFI_DISK_READ_EX]=6,
		[EFI_DISK_WRITE_EX]=6,
		[EFI_DISK_FLUSH_EX]=2,
		[EFI_EXT_SCSI_PASS_THRU]=5,
		[EFI_EXT_SCSI_GET_NEXT_TARGET_LUN]=3,
		[EFI_EXT_SCSI_BUILD_DEVICE_PATH]=4,
		[EFI_EXT_SCSI_GET_TARGET_LUN]=4,
		[EFI_EXT_SCSI_RESET_CHANNEL]=1,
		[EFI_EXT_SCSI_RESET_TARGET_LUN]=3,
		[EFI_EXT_SCSI_GET_NEXT_TARGET]=2,
		[EFI_NVM_EXPRESS_PASS_THRU]=4,
		[EFI_NVM_EXPRESS_GET_NEXT_NAMESPACE]=2,
		[EFI_NVM_EXPRESS_BUILD_DEVICE_PATH]=3,
		[EFI_NVM_EXPRESS_GET_NAMESPACE]=3,
	};
	return method<ARRAY_SIZE(counts)?counts[method]:0;
}

static const efi_provider_ops block_provider={
	.vm_safe=true,
	.type=EFI_PROVIDER_BLOCK,
	.create=create_block,
	.refresh=refresh_devices,
	.destroy=destroy_block,
	.cancel=efi_block_cancel_domain,
	.quiesce=efi_block_quiesce,
	.invoke=efi_block_invoke,
	.argument_count=block_argument_count,
	.device=device_description,
	.handle_disk=handle_disk,
};

REGISTER_EFI_PROVIDER(block_provider);

efi_status efi_block_device_handle(efi_domain*domain,uint64_t id,uintn_t*handle,void**path,size_t*size){
	efi_block_state*state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	if(!state)return EFI_NOT_FOUND;
	efi_status status=EFI_NOT_FOUND;
	mutex_lock_uninterruptible(&state->devices_lock);
	efi_block_device*device=find_id(state,id);
	if(device&&device->present){
		efi_block_backing*backing=(void*)mm_phys_to_virt(device->backing);
		void*copy=malloc(device->path_size);
		if(!copy)status=EFI_OUT_OF_RESOURCES;
		else{
			memcpy(copy,backing->path,device->path_size);
			*path=copy,*size=device->path_size,*handle=device->backing;
			status=EFI_SUCCESS;
		}
	}
	mutex_unlock(&state->devices_lock);
	return status;
}

efi_status efi_block_device_by_dev(efi_domain*domain,dev_t dev,uint64_t*id,uintn_t*handle,void**path,size_t*size){
	gendisk*disk=blk_disk_get_by_dev(dev);
	if(!disk)return EFI_NOT_FOUND;
	*id=disk->registry_id;
	blk_disk_put(disk);
	return efi_block_device_handle(domain,*id,handle,path,size);
}
