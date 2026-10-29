/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-private.h"

static const efi_guid disk_path_guid={0x8aa3cf85,0x81b8,0x4c8f,{0xa4,0x56,0x5a,0x1d,0xc8,0x59,0x47,0xa8}};
static const efi_guid system_partition_guid={0xc12a7328,0xf81f,0x11d2,{0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b}};

typedef enum efi_partition_path_format{
	EFI_PARTITION_PATH_MBR=1,
	EFI_PARTITION_PATH_GPT=2,
}efi_partition_path_format;

typedef enum efi_partition_signature_type{
	EFI_PARTITION_SIGNATURE_NONE,
	EFI_PARTITION_SIGNATURE_MBR,
	EFI_PARTITION_SIGNATURE_GUID,
}efi_partition_signature_type;

enum efi_mbr_partition_kind{
	EFI_MBR_SYSTEM_PARTITION=0xEF,
};

typedef struct cdecl_attr(packed) efi_disk_vendor_path{
	efi_device_path_protocol header;
	efi_guid guid;
	uint64_t id;
	uint64_t dev;
}efi_disk_vendor_path;

int efi_block_device_path(efi_block_device*device,const efi_block_device*parent){
	efi_block_backing*backing=(void*)mm_phys_to_virt(device->backing);
	size_t used=0;
	if(parent){
		if(parent->path_size<sizeof(efi_device_path_protocol))return EINVAL;
		used=parent->path_size-sizeof(efi_device_path_protocol);
		efi_block_backing*parent_backing=(void*)mm_phys_to_virt(parent->backing);
		memcpy(backing->path,parent_backing->path,used);
	}
	const blk_partition_info*partition=&device->record.partition;
	if(parent&&partition->scheme==BLK_PARTITION_ELTORITO){
		cdrom_device_path node={
			.header={MEDIA_DEVICE_PATH,MEDIA_CDROM_DP,sizeof(cdrom_device_path)},
			.boot_entry=partition->boot_entry,
			.part_start=partition->start_lba,
			.part_size=partition->size_lba,
		};
		if(sizeof(node)+used+sizeof(efi_device_path_protocol)>sizeof(backing->path))return E2BIG;
		memcpy(backing->path+used,&node,sizeof(node));
		used+=sizeof(node);
	}else if(parent&&partition->scheme!=BLK_PARTITION_NONE){
		harddrive_device_path node={
			.header={MEDIA_DEVICE_PATH,MEDIA_HARDDRIVE_DP,sizeof(harddrive_device_path)},
			.part_number=partition->number,
			.part_start=partition->start_lba,
			.part_size=partition->size_lba,
		};
		if(partition->scheme==BLK_PARTITION_GPT){
			node.mbr_type=EFI_PARTITION_PATH_GPT;
			node.signature_type=EFI_PARTITION_SIGNATURE_GUID;
			memcpy(node.signature,partition->unique_guid,sizeof(node.signature));
		}else{
			node.mbr_type=EFI_PARTITION_PATH_MBR;
			node.part_number=partition->mbr_relative_number?:partition->number;
			node.signature_type=partition->mbr_disk_signature?EFI_PARTITION_SIGNATURE_MBR:EFI_PARTITION_SIGNATURE_NONE;
			if(partition->mbr_disk_signature)
				memcpy(node.signature,&partition->mbr_disk_signature,sizeof(partition->mbr_disk_signature));
		}
		if(sizeof(node)+used+sizeof(efi_device_path_protocol)>sizeof(backing->path))return E2BIG;
		memcpy(backing->path+used,&node,sizeof(node));
		used+=sizeof(node);
	}else{
		efi_disk_vendor_path node={
			.header={HARDWARE_DEVICE_PATH,HW_VENDOR_DP,sizeof(efi_disk_vendor_path)},
			.guid=disk_path_guid,
			.id=device->id,
			.dev=device->record.dev,
		};
		if(sizeof(node)+used+sizeof(efi_device_path_protocol)>sizeof(backing->path))return E2BIG;
		memcpy(backing->path+used,&node,sizeof(node));
		used+=sizeof(node);
	}
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(efi_device_path_protocol)};
	memcpy(backing->path+used,&end,sizeof(end));
	device->path_size=used+sizeof(end);
	return 0;
}

void efi_block_partition_info(efi_block_device*device){
	efi_block_backing*backing=(void*)mm_phys_to_virt(device->backing);
	efi_partition_info_protocol*info=&backing->partition;
	const blk_partition_info*partition=&device->record.partition;
	memset(info,0,sizeof(*info));
	info->revision=EFI_PARTITION_INFO_PROTOCOL_REVISION;
	switch(partition->scheme){
		case BLK_PARTITION_MBR:
			info->type=EFI_PARTITION_MBR;
			info->system=partition->mbr_type==EFI_MBR_SYSTEM_PARTITION;
			memcpy(&info->info.mbr,partition->mbr_entry,sizeof(info->info.mbr));
			break;
		case BLK_PARTITION_GPT:
			info->type=EFI_PARTITION_GPT;
			info->system=!memcmp(partition->type_guid,&system_partition_guid,sizeof(system_partition_guid));
			memcpy(&info->info.gpt,partition->gpt_entry,sizeof(info->info.gpt));
			break;
		case BLK_PARTITION_NONE:case BLK_PARTITION_ELTORITO:info->type=EFI_PARTITION_OTHER;break;
	}
}
