/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/storage/block-registry.h>
#include<kernel/core/kernel.h>

static bool allow_while_mounted;

static gendisk*whole_disk(gendisk*disk){
	while(disk&&disk->parent)disk=disk->parent;
	return disk;
}

bool blk_raw_write_while_mounted_allowed(void){
	return __atomic_load_n(&allow_while_mounted,__ATOMIC_ACQUIRE);
}

void blk_raw_write_set_while_mounted_allowed(bool allowed){
	__atomic_store_n(&allow_while_mounted,allowed,__ATOMIC_RELEASE);
}

bool blk_raw_write_is_unprotected(gendisk*disk,void*token){
	gendisk*root=whole_disk(disk);
	bool unprotected=false;
	if(!root||!token)return false;
	spinlock_lock(&root->claim_lock);
	unprotected=root->raw_owner==token&&root->raw_write_unprotected;
	spinlock_unlock(&root->claim_lock);
	return unprotected;
}

bool blk_raw_write_protected(gendisk*disk){
	gendisk*root=whole_disk(disk);
	bool protected;
	if(!root)return true;
	if(blk_disk_read_only(disk)&&!disk->erase_read_only)return true;
	if(blk_raw_write_while_mounted_allowed())return false;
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
		bool mounted;
		bool allowed=blk_raw_write_while_mounted_allowed();
		spinlock_lock(&root->claim_lock);
		mounted=root->claim_holder||root->shared_claim_count||root->range_claims;
		if(root->raw_owner||root->rescan_active)r=EBUSY;
		else if(mounted&&allowed){
			root->raw_owner=token;
			root->raw_write_claim=false;
			root->raw_write_unprotected=true;
			r=0;
		}else if(root->shared_claim_count||
			(root->claim_holder&&(!file_owner||root->partition_editor!=token)))r=EBUSY;
		else{
			root->claim_holder=token;
			root->claim_count=1;
			root->raw_owner=token;
			root->raw_write_claim=root->partition_editor!=token;
			root->raw_write_unprotected=allowed;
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
	bool claim;
	bool warn;
	if(!root||!token)return;
	spinlock_lock(&root->claim_lock);
	claim=root->raw_write_claim;
	warn=root->raw_owner!=token||
		(claim&&(root->claim_holder!=token||root->claim_count!=1));
	if(WARN_ON(warn)){
		spinlock_unlock(&root->claim_lock);
		return;
	}
	if(claim&&root->partition_editor!=token){
		root->claim_holder=NULL;
		root->claim_count=0;
	}
	root->raw_owner=NULL;
	root->raw_write_claim=false;
	root->raw_write_unprotected=false;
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
		root->raw_write_claim=false;
		root->raw_write_unprotected=false;
		spinlock_unlock(&root->claim_lock);
	}
	mutex_unlock(&root->raw_io_lock);
exit_disk:
	blk_disk_exit_io(disk);
	if(!r&&changed)blk_disk_notify_policy_change(disk);
	return r;
}
