/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Block device filesystem operations
 *
 */

#define TAG "block"
#include<kernel/storage/block.h>
#include<kernel/fs/buffer.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/fs/device-groups.h>
#include<kernel/fs/accounts.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/capable.h>
#include<kernel/task/workqueue.h>
#include"block-inventory-private.h"
#include"block-registry-private.h"
#include"block-partition-private.h"
#include"block-test-hook.h"
#include<install/block-target.h>

typedef struct disk_claim{
	sector_t start;
	sector_t count;
}disk_claim;

#ifdef CONFIG_FULL_SELFTEST
static void disk_remove_test_trace(gendisk*d,const char*stage){
	if(!d||strncmp(d->name,"deferred-part",13))return;
	log_debug("del_disk %s: %s",d->name,stage);
}
#else
#define disk_remove_test_trace(d,stage) do{}while(0)
#endif

#ifdef CONFIG_FULL_SELFTEST
static int block_test_add_disk_error;
static blk_test_hook disk_post_reserve_test_hook;
static blk_test_hook disk_close_test_hook;

static void blk_disk_test_hooks_init(void){
	blk_test_hook_init(&disk_post_reserve_test_hook);
	blk_test_hook_init(&disk_close_test_hook);
}
KERNEL_CONSTRUCTOR(blk_disk_test_hooks_init);

void blk_disk_test_fail_add_disk(int error){
	__atomic_store_n(&block_test_add_disk_error,error,__ATOMIC_RELEASE);
}

void blk_disk_test_set_post_reserve_hook(blk_disk_test_hook hook,void*private){
	blk_test_hook_set(&disk_post_reserve_test_hook,hook,private);
}

void blk_disk_test_set_close_hook(blk_disk_test_hook hook,void*private){
	blk_test_hook_set(&disk_close_test_hook,hook,private);
}
#endif

static void(*disk_release_locked(gendisk*d,bool ignore_inflight))(gendisk*){
	if(!d||!(d->removing||d->removal_pending)||d->openers||d->retry_active||
	   (!ignore_inflight&&d->in_flight)||!d->ops||!d->ops->release)return NULL;
	d->removal_pending=true;
	d->retry_active=true;
	return d->ops->release;
}

/* Under lifetime_lock, with the count that dropped: once it is let go, the release may free the disk. */
void blk_disk_retry_release_locked(gendisk*d){
	if((d->removing||d->removal_pending)&&!d->openers&&!d->in_flight&&
	   !d->retry_active&&d->ops&&d->ops->release)
		(void)queue_work(system_wq,&d->deferred_release);
}

static void disk_retry_release_workfn(work_struct*work){
	gendisk*d=container_of_work(work,gendisk,deferred_release);
	void(*release)(gendisk*)=NULL;
	uintn_t flags;
	if(!d)return;
	flags=spinlock_lock_irqsave(&d->lifetime_lock);
	release=disk_release_locked(d,false);
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	if(release)release(d);
}

static void disk_parent_open_put(gendisk*root){
	void(*release)(gendisk*)=NULL;
	uintn_t flags;
	if(!root)return;
	flags=spinlock_lock_irqsave(&root->lifetime_lock);
	WARN_ON(!root->openers);
	if(root->openers)root->openers--;
	release=disk_release_locked(root,true);
	spinlock_unlock_irqrestore(&root->lifetime_lock,flags);
	if(release)release(root);
}

static int disk_open(file*fo,void*data){
	gendisk*d=data;
	gendisk*retry_root=NULL;
	bool parent_ref=false;
	int r=0;
	if(unlikely(!fo||!d))RET(EINVAL);
	if(unlikely((fo->flags&FILE_WRITE)&&blk_disk_read_only(d)&&!d->erase_read_only))RET(EROFS);
	if(unlikely((fo->flags&FILE_WRITE)&&blk_raw_write_protected(d)))RET(EBUSY);
	for(gendisk*at=d->parent;at;at=at->parent){
		uintn_t flags=spinlock_lock_irqsave(&at->lifetime_lock);
		if(unlikely(!at->registered||at->removing||at->removal_pending))r=ENODEV;
		spinlock_unlock_irqrestore(&at->lifetime_lock,flags);
		if(r)return r;
	}
	if(d->parent){
		retry_root=d;
		while(retry_root->parent)retry_root=retry_root->parent;
		uintn_t root_flags=spinlock_lock_irqsave(&retry_root->lifetime_lock);
		if(unlikely(!retry_root->registered||retry_root->removing||
			retry_root->removal_pending))r=ENODEV;
		else if(unlikely(retry_root->openers==UINT_MAX))r=EOVERFLOW;
		else retry_root->openers++,parent_ref=true;
		spinlock_unlock_irqrestore(&retry_root->lifetime_lock,root_flags);
		if(r)return r;
	}
	if(d->ops&&d->ops->open_reserve){
		if((r=d->ops->open_reserve(d)))goto fail_parent;
#ifdef CONFIG_FULL_SELFTEST
		blk_test_hook_call(&disk_post_reserve_test_hook,d);
#endif
	}else{
		if(d->ops&&d->ops->open_allowed&&!d->ops->open_allowed(d)){
			r=ENXIO;
			goto fail_parent;
		}
		uintn_t flags=spinlock_lock_irqsave(&d->lifetime_lock);
		if(unlikely(!d->registered||d->removing))r=ENODEV;
		else if(unlikely(d->openers==UINT_MAX||d->file_openers==UINT_MAX))r=EOVERFLOW;
		else d->openers++,d->file_openers++;
		spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
		if(unlikely(r))goto fail_parent;
	}
	fo->private=d;
	fo->block_claim = NULL;
	fo->pos=0;
	return 0;
fail_parent:
	if(parent_ref)disk_parent_open_put(retry_root);
	return r;
}

static int disk_get_size(file*fo,size_t*size){
	gendisk*d=fo?fo->private:NULL;
	sector_t capacity;
	if(unlikely(!d||!size))RET(EINVAL);
	uintn_t flags=spinlock_lock_irqsave(&d->lifetime_lock);
	capacity=d->capacity;
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	if(unlikely(capacity>SIZE_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	*size=(size_t)capacity*BLOCK_SECTOR_SIZE;
	return 0;
}

unsigned blk_alignment_granularity(const gendisk*disk){
	unsigned physical;
	if(unlikely(!disk))return 0;
	physical=disk->physical_block_size?disk->physical_block_size:
		(disk->logical_block_size?:BLOCK_SECTOR_SIZE);
	return disk->minimum_io_size>physical?disk->minimum_io_size:physical;
}

unsigned blk_disk_alignment_offset(const gendisk*disk,sector_t start_sector){
	unsigned granularity,sectors,shift;
	if(unlikely(!disk))return 0;
	granularity=blk_alignment_granularity(disk);
	if(!granularity)return 0;
	sectors=granularity/BLOCK_SECTOR_SIZE;
	shift=sectors?(unsigned)(start_sector%sectors)*BLOCK_SECTOR_SIZE:0;
	return (unsigned)(((uint64_t)disk->alignment_offset+
		granularity-shift)%granularity);
}

static int disk_io(
	file*fo,void*buff,size_t len,size_t*done,bool write,void*holder,
	bool unprotected,off_t*pos,bool direct
){
	gendisk*d=fo?fo->private:NULL;
	size_t disk_size, total = 0, chunk, off, max_io;
	unsigned block;
	char*bounce;
	off_t start=file_io_offset(fo,pos);
	int r=0;
	if(unlikely(!d||!buff||!done||start<0))RET(EINVAL);
	*done=0;
	if(unlikely((r=disk_get_size(fo,&disk_size))!=0))RET(r);
	block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	if((direct||has_bit(fo->flags,FILE_DIRECT))&&
		((uint64_t)start%block||len%block))RET(EINVAL);
	if((size_t)start>=disk_size||len==0)return 0;
	len=MIN(len,disk_size-(size_t)start);
	block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(bdev_has_buffers(d)){
		uint64_t generation=blk_disk_media_generation(d);
		if(write)r=mbuf_write(d,generation,start,buff,len,holder,NULL,unprotected,done);
		else r=mbuf_read(d,generation,start,buff,len,done);
		file_io_advance(fo,pos,*done);
		return r;
	}
	max_io = MAX((size_t)block, d->max_raw_io_bytes);
	max_io -= max_io % block;
	bounce = NULL;
	while(total<len){
		uint64_t at=(uint64_t)start+total;
		sector_t sector;
		off=(size_t)(at%block);
		sector=(at-off)/BLOCK_SECTOR_SIZE;
		chunk=MIN(len-total,(size_t)block-off);
		if(off||chunk<block){
			if (!bounce && !(bounce = malloc(block))) {
				r = ENOMEM;
				break;
			}
			if(unlikely((r=blk_read(d,sector,bounce,block))!=0))break;
			if(write){
				memcpy(bounce+off,(char*)buff+total,chunk);
				r=blk_write_owner_unprotected(
					d,sector,bounce,block,holder,unprotected);
			}else memcpy((char*)buff+total,bounce+off,chunk);
		} else {
			chunk = MIN(len - total, max_io);
			chunk -= chunk % block;
			if (write)
				r = blk_write_owner_unprotected(
					d, sector, (char *)buff + total, chunk, holder,
					unprotected);
			else
				r = blk_read(d, sector, (char *)buff + total, chunk);
		}
		if(unlikely(r!=0))break;
		total+=chunk;
	}
	free(bounce);
	file_io_advance(fo,pos,total);
	*done=total;
	return r;
}

static int disk_read(file*fo,void*buff,size_t len,size_t*done,off_t*pos){
	return disk_io(fo,buff,len,done,false,NULL,false,pos,false);
}

static int disk_read_direct(file*fo,void*buff,size_t len,size_t*done,off_t*pos){
	return disk_io(fo,buff,len,done,false,NULL,false,pos,true);
}

static int disk_write_common(
	file*fo,const void*buff,size_t len,size_t*done,off_t*pos,bool direct
){
	gendisk*d=fo?fo->private:NULL;
	int r;
	bool took_lock;
	if((r=blk_raw_write_begin_owner(d,fo,fo,&took_lock)))return r;
	r=disk_io(fo,(void*)buff,len,done,true,fo,
		blk_raw_write_is_unprotected(d,fo),pos,direct);
	blk_raw_write_end_owner(d,fo,fo,took_lock);
	return r;
}

static int disk_write(file*fo,const void*buff,size_t len,size_t*done,off_t*pos){
	return disk_write_common(fo,buff,len,done,pos,false);
}

static int disk_write_direct(
	file*fo,const void*buff,size_t len,size_t*done,off_t*pos
){
	return disk_write_common(fo,buff,len,done,pos,true);
}

static int disk_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	gendisk*d=fo?fo->private:NULL;
	uint64_t size;
	int setting;
	if(unlikely(!d||!result))RET(EINVAL);
	if(d->ops&&d->ops->ioctl){
		int r=d->ops->ioctl(d,fo,action,value,mm,result);
		if(r!=ENOTTY)return r;
	}
	if(!mm)RET(EFAULT);
	switch(action){
		case BLKROGET:
			setting=blk_disk_read_only(d);
			return mm_copy_to_user(mm,value,&setting,sizeof(setting));
		case BLKROSET:
			if(!ns_capable(NULL,NS_CAP_SYS_ADMIN))RET(EACCES);
			if(unlikely(blk_claimed(d)))RET(EBUSY);
			if(mm_copy_from_user(mm,&setting,value,sizeof(setting))!=0)RET(EFAULT);
			return blk_disk_set_read_only(d,setting!=0);
		case BLKSSZGET:
			setting=d->logical_block_size?:BLOCK_SECTOR_SIZE;
			return mm_copy_to_user(mm,value,&setting,sizeof(setting));
		case BLKPBSZGET:
			setting=d->physical_block_size?d->physical_block_size:
				(d->logical_block_size?:BLOCK_SECTOR_SIZE);
			return mm_copy_to_user(mm,value,&setting,sizeof(setting));
		case BLKALIGNOFF:
			setting=d->parent?(int)d->alignment_offset:
				(int)blk_disk_alignment_offset(d,0);
			return mm_copy_to_user(mm,value,&setting,sizeof(setting));
		case BLKGETSIZE64:
			if(unlikely(d->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
			size=d->capacity*BLOCK_SECTOR_SIZE;
			return mm_copy_to_user(mm,value,&size,sizeof(size));
		case BLKGETDISKSEQ:
			size=blk_disk_sequence(d);
			return mm_copy_to_user(mm,value,&size,sizeof(size));
		case INSTALL_BLOCK_QUERY:{
			install_block_target_info info={0};
			if(unlikely(d->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
			info.version=INSTALL_BLOCK_QUERY_VERSION;
			info.scheme=d->partition.scheme;
			info.number=d->partition.number;
			info.flags=(d->parent?INSTALL_BLOCK_TARGET_HAS_PARENT:0U)|
				(blk_disk_read_only(d)?INSTALL_BLOCK_TARGET_READ_ONLY:0U)|
				(d->discard_zeroes?INSTALL_BLOCK_TARGET_DISCARD_ZEROES:0U);
			info.capacity_bytes=d->capacity*BLOCK_SECTOR_SIZE;
			info.start_lba=d->partition.start_lba;
			info.size_lba=d->partition.size_lba;
			memcpy(info.type_guid,d->partition.type_guid,sizeof(info.type_guid));
			memcpy(info.unique_guid,d->partition.unique_guid,sizeof(info.unique_guid));
			strlcpy(info.label,d->part_label,sizeof(info.label));
			if(d->parent)strlcpy(info.parent,d->parent->name,sizeof(info.parent));
			return mm_copy_to_user(mm,value,&info,sizeof(info));
		}
		case INSTALL_BLOCK_CLAIM:{
			install_block_claim claim;
			disk_claim*state;
			int r;
			if(!(fo->flags&FILE_WRITE))RET(EBADF);
			if((r=mutex_lock(&fo->pos_lock)))return r;
			if (fo->block_claim) {
				mutex_unlock(&fo->pos_lock);
				return EBUSY;
			}
			if(mm_copy_from_user(mm,&claim,value,sizeof(claim))!=0){
				mutex_unlock(&fo->pos_lock);
				RET(EFAULT);
			}
			if(!claim.length||claim.offset%BLOCK_SECTOR_SIZE||
			   claim.length%BLOCK_SECTOR_SIZE){
				mutex_unlock(&fo->pos_lock);
				RET(EINVAL);
			}
			if(claim.offset>UINT64_MAX-claim.length){
				mutex_unlock(&fo->pos_lock);
				RET(EFBIG);
			}
			if(claim.offset/BLOCK_SECTOR_SIZE>d->capacity||
			   claim.length/BLOCK_SECTOR_SIZE>d->capacity-claim.offset/BLOCK_SECTOR_SIZE)
				{
					mutex_unlock(&fo->pos_lock);
					RET(EFBIG);
				}
			if(!(state=zalloc(sizeof(*state)))){
				mutex_unlock(&fo->pos_lock);
				RET(ENOMEM);
			}
			state->start=claim.offset/BLOCK_SECTOR_SIZE;
			state->count=claim.length/BLOCK_SECTOR_SIZE;
			if((r=blk_claim_range(d,fo,state->start,state->count))){
				free(state);
				mutex_unlock(&fo->pos_lock);
				return r;
			}
			fo->block_claim = state;
			mutex_unlock(&fo->pos_lock);
			return 0;
		}
		case INSTALL_BLOCK_RELEASE:{
			disk_claim*state;
			int r;
			if((r=mutex_lock(&fo->pos_lock)))return r;
			state = fo->block_claim;
			if(!state){mutex_unlock(&fo->pos_lock);RET(EINVAL);}
			blk_release_range(d,fo,state->start,state->count);
			fo->block_claim = NULL;
			free(state);
			mutex_unlock(&fo->pos_lock);
			return 0;
		}
		case BLKDISCARD:
		case BLKSECDISCARD:{
			uint64_t range[2];
			if(!(fo->flags&FILE_WRITE))RET(EBADF);
			if(!ns_capable(NULL,NS_CAP_SYS_ADMIN))RET(EACCES);
			if(mm_copy_from_user(mm,range,value,sizeof(range))!=0)RET(EFAULT);
			if(!range[1])RET(EINVAL);
			if(range[0]%BLOCK_SECTOR_SIZE)RET(EINVAL);
			if(range[0]>UINT64_MAX-range[1])RET(EFBIG);
			if(range[1]>SIZE_MAX)RET(EOVERFLOW);
			return blk_discard(d,range[0]/BLOCK_SECTOR_SIZE,
				(size_t)range[1],action==BLKSECDISCARD);
		}
		case INSTALL_BLOCK_TXN_BEGIN:{
			install_block_transaction transaction={0};
			if(!(fo->flags&FILE_WRITE))RET(EBADF);
			if(mm_copy_from_user(mm,&transaction,value,sizeof(transaction)))RET(EFAULT);
			if(transaction.version!=INSTALL_BLOCK_QUERY_VERSION||
				!transaction.length_bytes||transaction.start_bytes%BLOCK_SECTOR_SIZE||
				transaction.length_bytes%BLOCK_SECTOR_SIZE)
				RET(EINVAL);
			return blk_transaction_begin(d,fo,transaction.start_bytes/BLOCK_SECTOR_SIZE,
				transaction.length_bytes/BLOCK_SECTOR_SIZE);
		}
		case INSTALL_BLOCK_TXN_END:
			return blk_transaction_end(d,fo);
		default:RET(ENOTTY);
	}
}

static int disk_close(file*fo){
	gendisk*d=fo?fo->private:NULL;
	disk_claim*claim=NULL;
	bool last=false,keep_openers=false,dropped_openers=false;
	gendisk*retry_root=NULL;
	int transaction_r=0;
	if(fo&&mutex_lock(&fo->pos_lock)==0){
		claim = fo->block_claim;
		if(claim&&d){
			blk_release_range(d,fo,claim->start,claim->count);
			fo->block_claim = NULL;
			free(claim);
		}
		mutex_unlock(&fo->pos_lock);
	}
	if(d){
		if(d->parent){
			retry_root=d;
			while(retry_root->parent)retry_root=retry_root->parent;
		}
		transaction_r=blk_transaction_end_wait(d,fo);
		if(!d->parent)(void)blk_partition_edit(fo,false);
		if(d->ops&&d->ops->close_release){
#ifdef CONFIG_FULL_SELFTEST
			blk_test_hook_call(&disk_close_test_hook,d);
#endif
			d->ops->close_release(d);
		}else{
			void(*release)(gendisk*disk)=NULL;
			uintn_t flags=spinlock_lock_irqsave(&d->lifetime_lock);
			WARN_ON(!d->file_openers);
			if(d->file_openers){
				d->file_openers--;
				last=!d->file_openers;
			}
			WARN_ON(!d->openers);
			if(last&&!d->parent&&d->ops&&d->ops->release){
				if(d->removing||d->removal_pending){
					if(d->openers)d->openers--,dropped_openers=true;
					release=disk_release_locked(d,true);
				}else{
					release=d->ops->release;
					keep_openers=true;
				}
			}
			if(!release&&!dropped_openers&&d->openers)d->openers--;
			spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
			if(release){
#ifdef CONFIG_FULL_SELFTEST
				blk_test_hook_call(&disk_close_test_hook,d);
#endif
				release(d);
				if(keep_openers){
					flags=spinlock_lock_irqsave(&d->lifetime_lock);
					if(d->openers)d->openers--;
					/* It may have started to go away meanwhile. */
					if(d->release_last)blk_disk_retry_release_locked(d);
					spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
				}
			}
		}
	}
	if(retry_root)disk_parent_open_put(retry_root);
	if(fo)fo->private=NULL;
	return transaction_r;
}

static void disk_last_fd(file*fo){
	if(fo&&fo->private)blk_release_holder(fo->private,fo);
}

static int disk_sync(file*fo){
	gendisk*d=fo?fo->private:NULL;
	if(unlikely(!d))RET(EINVAL);
	return blk_flush(d);
}

static size_t disk_direct_alignment(file*fo){
	gendisk*d=fo?fo->private:NULL;
	return d?(d->logical_block_size?:BLOCK_SECTOR_SIZE):0;
}

static const file_operations disk_fops={
	.open=disk_open,
	.close=disk_close,
	.last_fd=disk_last_fd,
	.read=disk_read,
	.write=disk_write,
	.read_direct=disk_read_direct,
	.write_direct=disk_write_direct,
	.ioctl=disk_ioctl,
	.sync=disk_sync,
	.direct_alignment=disk_direct_alignment,
	.positional_io=true,
	.get_size=disk_get_size,
};

gendisk*blk_file_disk(file*fo){
	return fo&&fo->type==FILE_BLOCK&&fo->ops==&disk_fops?fo->private:NULL;
}

int blk_partition_edit(file*fo,bool acquire){
	gendisk*d=blk_file_disk(fo);
	if(!d||d->parent||!(fo->flags&FILE_WRITE))return EINVAL;
	if(acquire&&blk_disk_read_only(d))return EROFS;
	return blk_partition_edit_claim(d,fo,acquire);
}

int blk_prepare_disk(gendisk*d){
	if(unlikely(!d||!d->name[0]||strlen(d->name)>=FILE_NAME_MAX))RET(EINVAL);
	if(unlikely(d->registered||d->registry_registered))RET(EEXIST);
	if(unlikely(!d->capacity||!d->queue||!d->ops||!d->ops->submit))RET(EINVAL);
	if(!d->logical_block_size)d->logical_block_size=BLOCK_SECTOR_SIZE;
	if(unlikely(d->logical_block_size<BLOCK_SECTOR_SIZE||d->logical_block_size%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(d->capacity%(d->logical_block_size/BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(d->physical_block_size&&d->physical_block_size%d->logical_block_size)RET(EINVAL);
	if(d->io_align>1&&(d->io_align&(d->io_align-1)))RET(EINVAL);
	if(!d->parent){
		init_rwsem(&d->media_lock);
		spinlock_init(&d->claim_lock);
		d->rescan_active=false;
		d->partition_editor=NULL;
		d->partition_owner=NULL,d->partition_owner_cpu=NULL;
		d->partition_owner_active=false,d->partition_scan=NULL;
		mutex_init(&d->partition_lock,"block-partitions");
		mutex_init(&d->raw_io_lock,"block-raw-io");
		d->transaction_wait=(wait_queue)wait_queue_initiator("block-transaction");
		d->transaction_generation=0;
		d->raw_owner=NULL;
		d->raw_write_claim=false;
		d->raw_write_unprotected=false;
	}
	spinlock_init(&d->lifetime_lock);
	d->probe_users=0,d->probe_stopped=false;
	completion_init(&d->probe_idle,"block-probe-idle");
	d->hardware_read_only|=d->read_only;
	d->openers=0,d->file_openers=0,d->in_flight=0,d->removing=false,
		d->removal_pending=false,d->remove_active=false;
	INIT_WORK(&d->deferred_release,disk_retry_release_workfn);
	return 0;
}

void blk_disk_device(gendisk*d,devfs_register_item*item){
	*item=(devfs_register_item){.name=d->name,.type=FILE_BLOCK,.rdev=d->dev,
		.mode=S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,
		.gid=DEVICE_GID_DISK,.ops=&disk_fops,.data=d};
	/*
	 * The removable media belong to the storage service: it is the one
	 * that writes to them, so that a program that only talks to the
	 * service cannot write to the disks themselves. Fixed disks stay
	 * root:disk with the default 0660 mode.
	 */
	if(d->removable){
		item->mode=S_IRUSR|S_IWUSR;
		item->uid=AUX_ACCOUNT_STORAGED_UID;
		item->gid=AUX_GROUP_STORAGED_GID;
	}
}

blk_disk_identity*blk_disk_identity_get(gendisk*disk){
	if(unlikely(!disk))return NULL;
	if(!disk->identity)disk->identity=zalloc(sizeof(*disk->identity));
	return disk->identity;
}

void blk_disk_identity_put(gendisk*disk){
	if(unlikely(!disk||disk->parent))return;
	free(disk->identity);
	disk->identity=NULL;
}

static int disk_add(gendisk*d,bool unprobed){
	int r,partition_result;
	devfs_register_item item;
#ifdef CONFIG_FULL_SELFTEST
	if(d&&(r=__atomic_exchange_n(&block_test_add_disk_error,0,__ATOMIC_ACQ_REL)))return r;
#endif
	if((r=blk_prepare_disk(d)))return r;
	d->probe_stopped=unprobed;
	spinlock_init(&d->stat_lock);
	d->stat_io_depth=0,d->stat_read_depth=0,d->stat_write_depth=0;
	d->stat_io_ticks=0,d->stat_time_in_queue=0;
	if((r=blk_disk_stats_publish(d)))return r;
	if((r=bdev_mapping_get(d))){
		blk_disk_stats_unpublish(d);
		return r;
	}
	d->mapping_registered=true;
	blk_disk_device(d,&item);
	r=devfs_register_owned(item.name,item.type,item.rdev,item.mode,
		item.ops,item.data,item.uid,item.gid);
	if(unlikely(r!=0)){
		d->mapping_registered=false;
		bdev_mapping_put(d);
		blk_disk_stats_unpublish(d);
		return r;
	}
	r=blk_registry_publish(d);
	if(unlikely(r!=0)){
		(void)devfs_unregister(d->name,FILE_BLOCK,d->dev);
		d->mapping_registered=false;
		bdev_mapping_put(d);
		blk_disk_stats_unpublish(d);
		return r;
	}
	/*
	 * Partition registration is best effort, just as it is on Linux: a
	 * usable whole-disk node must not disappear merely because sector zero
	 * has no valid partition table. Partitions call add_disk() recursively,
	 * and their parent pointer keeps them out of the parser.
	 */
	if(r==0&&!d->parent&&!d->no_partition_scan){
		partition_result=blk_parse_partitions(d);
		if(partition_result!=0&&partition_result!=ENOENT)
			log_debug("%s: partition scan failed: %s",d->name,strerror(partition_result));
	}
	return r;
}

int add_disk(gendisk*d){
	return disk_add(d,false);
}

#ifdef CONFIG_FULL_SELFTEST
/* No metadata probe can reach the disk, not even while it is published. */
int blk_disk_test_add_unprobed(gendisk*d){
	return disk_add(d,true);
}
#endif

/*
 * A removal that failed part way leaves a disk that is still wholly published.
 * It takes probes again, and the event after that tells whoever skipped it in
 * the meantime to look again.
 */
static void disk_removal_failed(gendisk*d,bool notify){
	uintn_t flags=spinlock_lock_irqsave(&d->lifetime_lock);
	bool reopen=d->registry_registered&&d->registered&&!d->removing&&!d->removal_pending;
	if(reopen){
		d->probe_stopped=false;
		completion_reinit(&d->probe_idle);
	}
	d->remove_active=false;
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	if(reopen&&notify)blk_registry_removing(d);
}

static int del_disk_internal(gendisk*d,bool notify){
	bool unpublish=false;
	bool remove_intent;
	int first_error=0,r=0;
	if(unlikely(!d))RET(EINVAL);
	disk_remove_test_trace(d,"begin");
	uintn_t flags=spinlock_lock_irqsave(&d->lifetime_lock);
	if(d->remove_active){
		spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
		RET(EBUSY);
	}
	remove_intent=d->removing||d->removal_pending;
	d->remove_active=true;
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	/*
	 * Forget URL mounts first: their cached backing opener must not keep
	 * removal busy. Fail before waiting for probes if real openers are
	 * already present, since a probe can sit behind a request whose owner
	 * waits for this removal. This is check-then-act: an opener arriving
	 * after the check is caught only by the final busy check.
	 * A pending removal must close the disk and wait: a probe that outlives
	 * the last holder would keep its close from completing the removal.
	 */
	file_url_forget_disk(d);
	flags=spinlock_lock_irqsave(&d->lifetime_lock);
	if(!remove_intent&&d->registered&&d->openers>d->probe_users){
		d->remove_active=false;
		spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
		buffer_release_retry(d);
		if(notify)blk_registry_removing(d);
		RET(EBUSY);
	}
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	blk_disk_probe_stop(d);
	disk_remove_test_trace(d,"probe stopped");
	flags=spinlock_lock_irqsave(&d->lifetime_lock);
	if(d->registry_registered)d->removing=true;
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	/* A volume URL access left mounted holds a claim; removal ends it. */
	file_url_forget_disk(d);
	disk_remove_test_trace(d,"forgot disk URLs");
	buffer_release_retry(d);
	disk_remove_test_trace(d,"retried filesystem release");
	buffer_written_flush(d);
	disk_remove_test_trace(d,"drained deferred buffer writes");
	flags=spinlock_lock_irqsave(&d->lifetime_lock);
	if(d->registry_registered&&(d->openers||d->in_flight||
		(d->parent?blk_range_claimed(d,0,d->capacity):blk_claimed(d)))){
		d->probe_stopped=false;
		completion_reinit(&d->probe_idle);
		d->removing=remove_intent;
		d->removal_pending=remove_intent;
		d->retry_active=false;
		d->remove_active=false;
		spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
		/* Tells holders to let go: a pending removal completes once they do. */
		if(notify)blk_registry_removing(d);
		disk_remove_test_trace(d,"busy return");
		RET(EBUSY);
	}
	if(d->registry_registered){
		d->removing=true;
		unpublish=true;
	}
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	/* Drain queues with a worker; never-queued fixtures have no work lifecycle. */
	if(d->queue&&d->queue->work.wq)flush_work(&d->queue->work);
	if(d->queue&&d->queue->progress_work.wq)
		flush_work(&d->queue->progress_work);
	if(d->queue&&d->queue->complete_work.wq)
		flush_work(&d->queue->complete_work);
	disk_remove_test_trace(d,"drained request queue");
	/* Partitions own independent devfs entries and lifetime counters. */
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++){
		gendisk*p=d->partitions[i];
		if(!p)continue;
		r=del_disk_internal(p,notify);
		if(!r){
			d->partitions[i]=NULL;
			free(p);
		}
		else if(!first_error){
			first_error=r;
			if(r==EINVAL)log_error("%s: partition %s removal returned EINVAL",d->name,p->name);
		}
	}
	disk_remove_test_trace(d,"drained partitions");
	if(first_error){
		flags=spinlock_lock_irqsave(&d->lifetime_lock);
		if(unpublish)d->removing=false;
		spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
		disk_removal_failed(d,notify);
		return first_error;
	}
	if(unpublish){
		disk_remove_test_trace(d,"before devfs unregister");
		r=devfs_unregister(d->name,FILE_BLOCK,d->dev);
		disk_remove_test_trace(d,"after devfs unregister");
		flags=spinlock_lock_irqsave(&d->lifetime_lock);
		if(!r)d->registered=false;
		else if(r!=EBUSY)d->removing=false;
		spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
		if(r){
			if(r==EINVAL)log_error("%s: devfs unregister returned EINVAL",d->name);
			/* EBUSY leaves the disk marked as going away, so it stays closed. */
			disk_removal_failed(d,notify);
			return r;
		}
	}
	flags=spinlock_lock_irqsave(&d->lifetime_lock);
	if(!d->registered&&d->removing){
		if(d->openers||d->in_flight)r=EBUSY;
		else d->removing=false,r=0;
	}else if(d->registered&&d->removing)r=EBUSY;
	else if(!d->registered)r=0;
	d->remove_active=false;
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	if(!r){
		bool published=d->registry_registered;
		disk_remove_test_trace(d,"before registry remove");
		blk_registry_remove(d);
		disk_remove_test_trace(d,"after registry remove");
		if(published){
			disk_remove_test_trace(d,"before block object flush");
			block_objects_flush();
			disk_remove_test_trace(d,"after block object flush");
		}
	}
	if(!r&&!first_error)blk_disk_stats_unpublish(d);
	if(!r&&!first_error)blk_disk_identity_put(d);
	if(!r&&!first_error&&d->mapping_registered){
		d->mapping_registered=false;
		bdev_mapping_put(d);
	}
	if(first_error)return first_error;
	disk_remove_test_trace(d,"finish");
	return r;
}

int blk_del_disk_locked(gendisk*d){
	return del_disk_internal(d,true);
}

static int del_disk_notify(gendisk*d,bool notify){
	gendisk*root=d;
	int r;
	if(!d)RET(EINVAL);
	while(root->parent)root=root->parent;
	disk_remove_test_trace(d,"before partition lock");
	if((r=mutex_lock(&root->partition_lock)))return r;
	disk_remove_test_trace(d,"after partition lock");
	r=del_disk_internal(d,notify);
	disk_remove_test_trace(d,"after internal removal");
	mutex_unlock(&root->partition_lock);
	return r;
}

int del_disk(gendisk*d){
	return del_disk_notify(d,true);
}

int del_disk_no_notify(gendisk*d){
	return del_disk_notify(d,false);
}
