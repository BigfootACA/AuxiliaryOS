/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-private.h"
#include"../boot-media.h"
#include<kernel/fs/devtmpfs.h>
#include<kernel/ns/capable.h>

/*
 * The providers reach disks from inside the kernel, past the permissions of
 * their nodes. So ask what an open of the node would: by the rights of the
 * Runtime, not of the task that runs one of its workers, and by the node as it
 * is now, since a disk may be taken back while a Runtime has it.
 */
bool efi_media_permitted(efi_domain*domain,const gendisk*disk,uint32_t want){
	if(domain->cred.kernel)return true;
	int r=devfs_permission(FILE_BLOCK,disk->dev,&domain->cred,want);
	// a disk without a node is nobody's but the administrator's
	if(r==ENXIO||r==ENODEV)return efi_domain_capable(domain,NS_CAP_SYS_ADMIN);
	return !r;
}

efi_status efi_block_access(efi_domain*domain,const gendisk*disk,efi_block_action action){
	if(!efi_media_permitted(domain,disk,PERM_READ))return EFI_ACCESS_DENIED;
	if(action==EFI_MEDIA_READ||efi_media_permitted(domain,disk,PERM_WRITE))return EFI_SUCCESS;
	return action==EFI_MEDIA_RESET?EFI_ACCESS_DENIED:EFI_WRITE_PROTECTED;
}

bool efi_media_id_permitted(efi_domain*domain,uint64_t id,uint32_t want){
	gendisk*disk=blk_disk_get_by_id(id);
	bool permitted=disk&&efi_media_permitted(domain,disk,want);
	blk_disk_put(disk);
	return permitted;
}
