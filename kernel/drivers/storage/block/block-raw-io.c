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

static int raw_begin(gendisk*disk,void*token,void*owner,bool erase){
	gendisk*root=whole_disk(disk);
	int r;
	if(!root||!token)RET(EINVAL);
	if((r=blk_disk_enter_io(root)))return r;
	if(disk!=root&&(r=blk_disk_enter_io(disk)))goto exit_root;
	bool nested=root->transaction_owner&&root->transaction_owner==owner&&
		root->transaction_disk==disk&&root->transaction_raw_token==token;
	if(root->transaction_owner&&root->transaction_owner==owner&&!nested){
		r=EBUSY;
		goto exit_disk;
	}
	if(!nested&&(r=mutex_lock(&root->raw_io_lock)))goto exit_disk;
	if(blk_disk_read_only(disk)&&!(erase&&disk->erase_read_only))r=EROFS;
	else if(!blk_disk_media_present(disk))r=ENOMEDIUM;
	else{
		bool allowed=blk_raw_write_while_mounted_allowed();
		spinlock_lock(&root->claim_lock);
		if(root->rescan_active||root->shared_claim_count)r=EBUSY;
		else if(owner==token&&root->partition_editor==token){
			root->raw_owner=token;
			root->raw_claim_token=token;
			r=0;
		}else if(root->claim_holder){
			if(root->claim_holder!=token||root->raw_owner!=token||
				(root->raw_claim_token&&root->raw_claim_token!=token)||
				(nested&&root->transaction_raw_token&&root->transaction_raw_token!=token))r=EBUSY;
			else if(nested&&root->transaction_raw_writers==UINT_MAX)r=EOVERFLOW;
			else{
				root->claim_count++;
				if(nested)root->transaction_raw_writers++;
				r=0;
			}
		}else if(allowed){
			root->raw_owner=token;
			root->raw_claim_token=token;
			root->raw_write_claim=false;
			root->raw_write_unprotected=true;
			r=0;
		}else{
			root->claim_holder=token;
			root->claim_count=1;
			root->raw_owner=token;
			if(!nested)root->raw_claim_token=token;
			else root->transaction_raw_token=token;
			root->raw_write_claim=root->partition_editor!=token;
			root->raw_write_unprotected=allowed;
			if(nested)root->transaction_raw_writers=1;
			r=0;
		}
		spinlock_unlock(&root->claim_lock);
	}
	if(!r)return 0;
	if(!nested)mutex_unlock(&root->raw_io_lock);
exit_disk:
	if(disk!=root)blk_disk_exit_io(disk);
exit_root:
	blk_disk_exit_io(root);
	return r;
}

int blk_raw_write_begin(gendisk*disk,void*token){
	return raw_begin(disk,token,NULL,false);
}

int blk_raw_write_begin_file(gendisk*disk,file*owner){
	return raw_begin(disk,owner,owner,false);
}

int blk_raw_erase_begin(gendisk*disk,void*token){
	return raw_begin(disk,token,NULL,true);
}

static void raw_end_owner(gendisk*disk,void*token,void*owner){
	gendisk*root=whole_disk(disk);
	bool claim;
	bool warn;
	if(!root||!token)return;
	bool nested=root->transaction_owner&&root->transaction_owner==owner&&
		root->transaction_disk==disk&&root->transaction_raw_token==token;
	spinlock_lock(&root->claim_lock);
	claim=root->raw_write_claim;
	warn=root->raw_owner!=token||
		(claim&&(root->claim_holder!=token||!root->claim_count));
	if(WARN_ON(warn)){
		spinlock_unlock(&root->claim_lock);
		return;
	}
	if(nested&&root->transaction_raw_writers)root->transaction_raw_writers--;
	if(root->claim_count)root->claim_count--;
	if(!root->claim_count){
		if(root->partition_editor==token)root->claim_count=1;
		else root->claim_holder=NULL;
		root->raw_owner=NULL;
		root->raw_claim_token=NULL;
	}
	root->raw_owner=NULL;
	root->raw_write_claim=false;
	root->raw_write_unprotected=false;
	spinlock_unlock(&root->claim_lock);
	if(!nested)mutex_unlock(&root->raw_io_lock);
	if(disk!=root)blk_disk_exit_io(disk);
	blk_disk_exit_io(root);
}

void blk_raw_write_end(gendisk*disk,void*token){
	raw_end_owner(disk,token,NULL);
}

int blk_raw_write_begin_owner(gendisk*disk,void*token,void*owner){
	return raw_begin(disk,token,owner,false);
}

void blk_raw_write_end_owner(gendisk*disk,void*token,void*owner){
	raw_end_owner(disk,token,owner);
}

int blk_transaction_begin(gendisk*disk,void*owner,sector_t start,sector_t count){
	gendisk*root=whole_disk(disk);
	sector_t absolute;
	int r;
	if(!root||!owner||!count||start>disk->capacity||count>disk->capacity-start)
		return EINVAL;
	if(disk->start_sector>UINT64_MAX-start)return EOVERFLOW;
	absolute=start+disk->start_sector;
	if(mutex_lock(&root->raw_io_lock))return EBUSY;
	r=blk_claim_range(disk,owner,start,count);
	if(r){
		mutex_unlock(&root->raw_io_lock);
		return r;
	}
	spinlock_lock(&root->claim_lock);
	if(root->transaction_owner)r=EBUSY;
	else root->transaction_owner=owner,root->transaction_disk=disk,
		root->transaction_raw_token=owner,root->transaction_raw_writers=0,
		root->raw_claim_token=owner,
		root->transaction_start=absolute,
		root->transaction_count=count;
	spinlock_unlock(&root->claim_lock);
	if(r){
		blk_release_range(disk,owner,start,count);
		mutex_unlock(&root->raw_io_lock);
		return r;
	}
	if(blk_disk_enter_io(root)||(disk!=root&&blk_disk_enter_io(disk))){
		blk_transaction_end(disk,owner);
		return ENODEV;
	}
	return 0;
}

void blk_transaction_end(gendisk*disk,void*owner){
	gendisk*root=whole_disk(disk);
	gendisk*transaction_disk=NULL;
	sector_t start=0,count=0;
	if(!root||!owner)return;
	spinlock_lock(&root->claim_lock);
	if(root->transaction_owner==owner){
		start=root->transaction_start;
		count=root->transaction_count;
		transaction_disk=root->transaction_disk;
		root->transaction_owner=NULL;
		root->transaction_disk=NULL;
		root->transaction_raw_token=NULL;
		root->transaction_raw_writers=0;
		root->raw_claim_token=NULL;
		root->transaction_start=0;
		root->transaction_count=0;
	}
	spinlock_unlock(&root->claim_lock);
	if(count&&transaction_disk){
		sector_t relative=start>=transaction_disk->start_sector?
			start-transaction_disk->start_sector:0;
		blk_release_range(transaction_disk,owner,relative,count);
	}
	if(transaction_disk){
		if(transaction_disk!=root)blk_disk_exit_io(transaction_disk);
		blk_disk_exit_io(root);
		mutex_unlock(&root->raw_io_lock);
	}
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
