/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/storage/block-registry.h>
#include<kernel/core/kernel.h>

static gendisk*whole_disk(gendisk*disk){
	while(disk&&disk->parent)disk=disk->parent;
	return disk;
}

bool blk_raw_write_protected(gendisk*disk){
	gendisk*root=whole_disk(disk);
	bool protected;
	if(!root)return true;
	if(blk_disk_read_only(disk)&&!disk->erase_read_only)return true;
	spinlock_lock(&root->claim_lock);
	protected=root->shared_claim_count||(root->claim_holder&&root->claim_holder!=root->raw_owner);
	spinlock_unlock(&root->claim_lock);
	return protected;
}

static int raw_begin(gendisk*disk,void*token,bool erase,bool file_owner){
	gendisk*root=whole_disk(disk);
	int r;
	if(!root||!token)RET(EINVAL);
	if((r=blk_disk_enter_io(root)))return r;
	if(disk!=root&&(r=blk_disk_enter_io(disk)))goto exit_root;
	if((r=mutex_lock(&root->raw_io_lock)))goto exit_disk;
	if(blk_disk_read_only(disk)&&!(erase&&disk->erase_read_only))r=EROFS;
	else if(!blk_disk_media_present(disk))r=ENOMEDIUM;
	else{
		spinlock_lock(&root->claim_lock);
		if(root->rescan_active||root->shared_claim_count||
		   (root->claim_holder&&(!file_owner||root->partition_editor!=token)))r=EBUSY;
		else{
			root->claim_holder=token;
			root->claim_count=1;
			root->raw_owner=token;
			r=0;
		}
		spinlock_unlock(&root->claim_lock);
	}
	if(!r)return 0;
	mutex_unlock(&root->raw_io_lock);
exit_disk:
	if(disk!=root)blk_disk_exit_io(disk);
exit_root:
	blk_disk_exit_io(root);
	return r;
}

int blk_raw_write_begin(gendisk*disk,void*token){
	return raw_begin(disk,token,false,false);
}

int blk_raw_write_begin_file(gendisk*disk,file*owner){
	return raw_begin(disk,owner,false,true);
}

int blk_raw_erase_begin(gendisk*disk,void*token){
	return raw_begin(disk,token,true,false);
}

void blk_raw_write_end(gendisk*disk,void*token){
	gendisk*root=whole_disk(disk);
	if(!root||!token)return;
	spinlock_lock(&root->claim_lock);
	if(WARN_ON(root->raw_owner!=token||root->claim_holder!=token||root->claim_count!=1)){
		spinlock_unlock(&root->claim_lock);
		return;
	}
	if(root->partition_editor!=token){
		root->claim_holder=NULL;
		root->claim_count=0;
	}
	root->raw_owner=NULL;
	spinlock_unlock(&root->claim_lock);
	mutex_unlock(&root->raw_io_lock);
	if(disk!=root)blk_disk_exit_io(disk);
	blk_disk_exit_io(root);
}

int blk_disk_set_read_only(gendisk*disk,bool read_only){
	gendisk*root=whole_disk(disk);
	unsigned char token;
	bool changed=false;
	int r;
	if(!root)RET(EINVAL);
	if((r=blk_disk_enter_io(disk)))return r;
	if((r=mutex_lock(&root->raw_io_lock)))goto exit_disk;
	spinlock_lock(&root->claim_lock);
	if(root->claim_holder||root->shared_claim_count)r=EBUSY;
	else{
		root->claim_holder=&token;
		root->claim_count=1;
		root->raw_owner=&token;
		r=0;
	}
	spinlock_unlock(&root->claim_lock);
	if(!r){
		spinlock_lock(&disk->lifetime_lock);
		if(!read_only&&disk->hardware_read_only)r=EROFS;
		else{
			changed=disk->read_only!=read_only;
			disk->read_only=read_only;
			r=0;
		}
		spinlock_unlock(&disk->lifetime_lock);
		spinlock_lock(&root->claim_lock);
		root->claim_holder=NULL;
		root->claim_count=0;
		root->raw_owner=NULL;
		spinlock_unlock(&root->claim_lock);
	}
	mutex_unlock(&root->raw_io_lock);
exit_disk:
	blk_disk_exit_io(disk);
	if(!r&&changed)blk_disk_notify_policy_change(disk);
	return r;
}
