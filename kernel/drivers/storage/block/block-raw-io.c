/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/storage/block-registry.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>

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

static bool raw_transaction_match(
	gendisk*root,gendisk*disk,void*owner,void*token
){
	return root->transaction_owner&&root->transaction_owner==owner&&
		root->transaction_disk==disk&&root->transaction_raw_token==token;
}

#ifdef CONFIG_FULL_SELFTEST
/*
 * A hook the self test uses: it stands for another holder that takes a
 * range of the disk at the very moment a raw write decides whether it may
 * have the disk. It runs after work outside the disk claim lock.
 */
static void(*blk_raw_write_test_hook)(gendisk*,void*);
static void*blk_raw_write_test_context;

void blk_raw_write_set_test_hook(void(*hook)(gendisk*,void*),void*context){
	blk_raw_write_test_hook=hook;
	blk_raw_write_test_context=context;
}
#endif
bool blk_raw_write_protected(gendisk*disk){
	gendisk*root=whole_disk(disk);
	bool protected,partial=false;
	if(!root)return true;
	if(blk_disk_read_only(disk)&&!disk->erase_read_only)return true;
	if(blk_raw_write_while_mounted_allowed())return false;
	spinlock_lock(&root->claim_lock);
	protected=root->shared_claim_count||(root->claim_holder&&root->claim_holder!=root->raw_owner);
	/* Only the whole-disk node can reach the partition table outside a mount. */
	if(disk==root)partial=blk_range_claim_partition_locked(root);
	spinlock_unlock(&root->claim_lock);
	return protected||partial;
}

static int raw_begin(
	gendisk*disk,void*token,void*owner,bool erase,bool*took_lock
){
	gendisk*root=whole_disk(disk);
	uint64_t generation;
	bool nested,foreign;
	int r;
	if(!root||!took_lock)RET(EINVAL);
	*took_lock=false;
	if(!token)RET(EINVAL);
	spinlock_lock(&root->claim_lock);
	nested=raw_transaction_match(root,disk,owner,token);
	generation=root->transaction_generation;
	foreign=root->transaction_owner&&!nested;
	spinlock_unlock(&root->claim_lock);
	if(foreign)RET(EBUSY);
	if((r=blk_disk_enter_io(root)))return r;
	if(disk!=root&&(r=blk_disk_enter_io(disk)))goto exit_root;
	if(!nested){
		if((r=mutex_lock(&root->raw_io_lock)))goto exit_disk;
		*took_lock=true;
	}
	if(blk_disk_read_only(disk)&&!(erase&&disk->erase_read_only))r=EROFS;
	else if(!blk_disk_media_present(disk))r=ENOMEDIUM;
	else{
		bool allowed=blk_raw_write_while_mounted_allowed();
		bool mounted;
		bool current_nested;
#ifdef CONFIG_FULL_SELFTEST
		if(blk_raw_write_test_hook)
			blk_raw_write_test_hook(disk,blk_raw_write_test_context);
#endif
		spinlock_lock(&root->claim_lock);
		mounted=root->claim_holder||root->shared_claim_count||root->range_claims;
		current_nested=raw_transaction_match(root,disk,owner,token)&&
			root->transaction_generation==generation;
		if(nested&&!current_nested)r=EBUSY;
		else if(!nested&&root->transaction_owner)r=EBUSY;
		else if(root->rescan_active)r=EBUSY;
		else if(!current_nested&&mounted&&allowed){
			root->raw_owner=token;
			root->raw_write_claim=false;
			root->raw_write_unprotected=true;
			r=0;
		}else if(root->shared_claim_count||
			(!current_nested&&disk==root&&blk_range_claim_partial_locked(root)))r=EBUSY;
		else if(!current_nested&&owner==token&&root->partition_editor==token){
			root->raw_owner=token;
			root->raw_claim_token=token;
			r=0;
		}else if(root->claim_holder){
			if(root->claim_holder!=token||root->raw_owner!=token||
				(root->raw_claim_token&&root->raw_claim_token!=token)||
				(current_nested&&root->transaction_raw_token!=token))r=EBUSY;
			else if(root->claim_count==UINT_MAX||
				(current_nested&&root->transaction_raw_writers==UINT_MAX))r=EOVERFLOW;
			else{
				root->claim_count++;
				if(current_nested)root->transaction_raw_writers++;
				r=0;
			}
		}else if(!current_nested&&allowed){
			root->raw_owner=token;
			root->raw_claim_token=token;
			root->raw_write_claim=false;
			root->raw_write_unprotected=true;
			r=0;
		/*
		 * A raw write through the whole-disk node may touch the
		 * partition table outside a mounted partition; a partition
		 * node is kept out of claimed ranges by the range checks.
		 * A nested transaction writer is the claim's own write.
		 */
		}else if(!current_nested&&disk==root&&
			blk_range_claim_partition_locked(root))r=EBUSY;
		else{
			root->claim_holder=token;
			root->claim_count=1;
			root->raw_owner=token;
			if(!current_nested)root->raw_claim_token=token;
			else root->transaction_raw_token=token;
			root->raw_write_claim=root->partition_editor!=token;
			root->raw_write_unprotected=allowed&&!current_nested;
			if(current_nested)root->transaction_raw_writers=1;
			r=0;
		}
		spinlock_unlock(&root->claim_lock);
	}
	if(!r)return 0;
	if(*took_lock)mutex_unlock(&root->raw_io_lock);
	*took_lock=false;
exit_disk:
	if(disk!=root)blk_disk_exit_io(disk);
exit_root:
	blk_disk_exit_io(root);
	return r;
}

int blk_raw_write_begin_owner(
	gendisk*disk,void*token,void*owner,bool*took_lock
){
	return raw_begin(disk,token,owner,false,took_lock);
}

int blk_raw_write_begin(gendisk*disk,void*token){
	bool took_lock;
	return blk_raw_write_begin_owner(disk,token,NULL,&took_lock);
}

int blk_raw_erase_begin(gendisk*disk,void*token){
	bool took_lock;
	return raw_begin(disk,token,NULL,true,&took_lock);
}

void blk_raw_write_end_owner(
	gendisk*disk,void*token,void*owner,bool took_lock
){
	gendisk*root=whole_disk(disk);
	bool claim;
	bool warn;
	if(!root||!token)return;
	bool transaction_writer;
	bool wake_writers=false;
	spinlock_lock(&root->claim_lock);
	transaction_writer=raw_transaction_match(root,disk,owner,token);
	claim=root->raw_write_claim;
	warn=root->raw_owner!=token||
		(claim&&(root->claim_holder!=token||!root->claim_count));
	if(WARN_ON(warn)){
		spinlock_unlock(&root->claim_lock);
		return;
	}
	if(transaction_writer&&root->transaction_raw_writers){
		root->transaction_raw_writers--;
		wake_writers=!root->transaction_raw_writers;
	}
	if((transaction_writer||claim)&&root->claim_count)root->claim_count--;
	if((transaction_writer||claim)&&!root->claim_count){
		if(root->partition_editor==token)root->claim_count=1;
		else root->claim_holder=NULL;
		root->raw_owner=NULL;
		root->raw_claim_token=NULL;
	}
	if(!transaction_writer||!root->transaction_raw_writers){
		root->raw_owner=NULL;
		root->raw_write_claim=false;
		root->raw_write_unprotected=false;
	}
	spinlock_unlock(&root->claim_lock);
	if(wake_writers)wait_queue_wake_one(&root->transaction_wait);
	if(took_lock)mutex_unlock(&root->raw_io_lock);
	if(disk!=root)blk_disk_exit_io(disk);
	blk_disk_exit_io(root);
}

void blk_raw_write_end(gendisk*disk,void*token){
	blk_raw_write_end_owner(disk,token,NULL,true);
}

int blk_transaction_begin(gendisk*disk,void*owner,sector_t start,sector_t count){
	gendisk*root=whole_disk(disk);
	sector_t absolute;
	int r;
	bool root_entered=false,disk_entered=false;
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
	if((r=blk_disk_enter_io(root)))goto unwind_claim;
	root_entered=true;
	if(disk!=root){
		if((r=blk_disk_enter_io(disk)))goto unwind_root;
		disk_entered=true;
	}
	spinlock_lock(&root->claim_lock);
	if(root->transaction_owner)r=EBUSY;
	else{
		root->transaction_owner=owner;
		root->transaction_disk=disk;
		root->transaction_raw_token=owner;
		root->transaction_raw_writers=0;
		root->raw_claim_token=owner;
		root->transaction_start=absolute;
		root->transaction_count=count;
		root->transaction_generation++;
		r=0;
	}
	spinlock_unlock(&root->claim_lock);
	if(!r)return 0;
	if(disk_entered)blk_disk_exit_io(disk);
	unwind_root:
	if(root_entered)blk_disk_exit_io(root);
	unwind_claim:
	blk_release_range(disk,owner,start,count);
	mutex_unlock(&root->raw_io_lock);
	return r;
}

int blk_transaction_end(gendisk*disk,void*owner){
	gendisk*root=whole_disk(disk);
	gendisk*transaction_disk=NULL;
	sector_t start=0,count=0;
	if(!root||!owner)RET(EINVAL);
	spinlock_lock(&root->claim_lock);
	if(!root->transaction_owner||root->transaction_owner!=owner){
		spinlock_unlock(&root->claim_lock);
		return EBUSY;
	}
	if(root->transaction_raw_writers){
		spinlock_unlock(&root->claim_lock);
		return EBUSY;
	}
	{
		start=root->transaction_start;
		count=root->transaction_count;
		transaction_disk=root->transaction_disk;
		root->transaction_owner=NULL;
		root->transaction_disk=NULL;
		root->transaction_raw_token=NULL;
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
	return 0;
}

int blk_transaction_end_wait(gendisk*disk,void*owner){
	gendisk*root=whole_disk(disk);
	int r;
	if(!root||!owner)RET(EINVAL);
	spinlock_lock(&root->claim_lock);
	if(root->transaction_owner!=owner){
		spinlock_unlock(&root->claim_lock);
		return 0;
	}
	spinlock_unlock(&root->claim_lock);
	for(;;){
		r=blk_transaction_end(disk,owner);
		if(r!=EBUSY)return r;
		spinlock_lock(&root->claim_lock);
		if(!root->transaction_owner||root->transaction_owner!=owner){
			spinlock_unlock(&root->claim_lock);
			return 0;
		}
		if(!root->transaction_raw_writers){
			spinlock_unlock(&root->claim_lock);
			continue;
		}
		r=wait_queue_wait_guarded_uninterruptible(
			&root->transaction_wait,&root->claim_lock
		);
		spinlock_unlock(&root->claim_lock);
		if(r){
			if(blk_transaction_end(disk,owner)){
				log_debug("block transaction %s could not end after a failed wait",
					root->raw_io_lock.wait.name);
				return r;
			}
			return 0;
		}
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
