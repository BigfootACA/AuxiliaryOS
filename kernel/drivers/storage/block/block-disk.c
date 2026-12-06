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
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/fs/device-groups.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/capable.h>
#include"block-registry-private.h"
#include"block-partition-private.h"
#include<install/block-target.h>

typedef struct disk_claim{
	sector_t start;
	sector_t count;
}disk_claim;

#ifdef CONFIG_FULL_SELFTEST
static int block_test_add_disk_error;

void blk_disk_test_fail_add_disk(int error){
	__atomic_store_n(&block_test_add_disk_error,error,__ATOMIC_RELEASE);
}
#endif

static int disk_open(file*fo,void*data){
	gendisk*d=data;
	int r=0;
	if(unlikely(!fo||!d))RET(EINVAL);
	if(unlikely((fo->flags&FILE_WRITE)&&blk_disk_read_only(d)&&!d->erase_read_only))RET(EROFS);
	if(unlikely((fo->flags&FILE_WRITE)&&blk_raw_write_protected(d)))RET(EBUSY);
	spinlock_lock(&d->lifetime_lock);
	if(unlikely(!d->registered||d->removing))r=ENODEV;
	else if(unlikely(d->openers==UINT_MAX))r=EOVERFLOW;
	else d->openers++;
	spinlock_unlock(&d->lifetime_lock);
	if(unlikely(r))return r;
	fo->private=d;
	fo->block_claim = NULL;
	fo->pos=0;
	return 0;
}

static int disk_get_size(file*fo,size_t*size){
	gendisk*d=fo?fo->private:NULL;
	if(unlikely(!d||!size))RET(EINVAL);
	if(unlikely(d->capacity>SIZE_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	*size=(size_t)d->capacity*BLOCK_SECTOR_SIZE;
	return 0;
}

static int disk_io(
	file*fo,void*buff,size_t len,size_t*done,bool write,void*holder,
	bool unprotected,off_t*pos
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
	if(has_bit(fo->flags,FILE_DIRECT)&&((uint64_t)start%block||len%block))RET(EINVAL);
	if((size_t)start>=disk_size||len==0)return 0;
	len=MIN(len,disk_size-(size_t)start);
	block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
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
	return disk_io(fo,buff,len,done,false,NULL,false,pos);
}

static int disk_write(
	file*fo,const void*buff,size_t len,size_t*done,off_t*pos
){
	gendisk*d=fo?fo->private:NULL;
	int r;
	bool took_lock;
	if((r=blk_raw_write_begin_owner(d,fo,fo,&took_lock)))return r;
	r=disk_io(fo,(void*)buff,len,done,true,fo,
		blk_raw_write_is_unprotected(d,fo),pos);
	blk_raw_write_end_owner(d,fo,fo,took_lock);
	return r;
}

static int disk_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	gendisk*d=fo?fo->private:NULL;
	uint64_t size;
	int setting;
	aux_block_identity identity;
	aux_block_range range;
	if(unlikely(!d||!mm||!result))RET(EINVAL);
	switch(action){
		case BLKROGET:
			setting=blk_disk_read_only(d);
			return mm_copy_to_user(mm,value,&setting,sizeof(setting));
		case BLKROSET:
			if(unlikely(blk_claimed(d)))RET(EBUSY);
			if(mm_copy_from_user(mm,&setting,value,sizeof(setting))!=0)RET(EFAULT);
			return blk_disk_set_read_only(d,setting!=0);
		case BLKSSZGET:
			setting=d->logical_block_size?:BLOCK_SECTOR_SIZE;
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
		case AUX_BLKGETMEDIA: {
			aux_block_media media = {0};

			if (d->parent)
				RET(ENOTTY);
			spinlock_lock(&d->lifetime_lock);
			media.virtio = d->identity && !strcmp(d->identity->bus, "virtio");
			if (!d->removable && d->lun_valid && d->lun < 128) {
				media.ufs = 1;
				media.lun = d->lun;
				media.ufs_device_crc = d->ufs_device_descriptor_crc;
				media.ufs_unit_crc = d->ufs_unit_descriptor_crc;
				media.writable_ufs = d->protection_valid && !d->write_protected &&
					!d->read_only && !d->hardware_read_only;
			}
			spinlock_unlock(&d->lifetime_lock);
			return mm_copy_to_user(mm, value, &media, sizeof(media));
		}
		case AUX_BLKGETIDENTITY:
			memzero(&identity,sizeof(identity));
			identity.diskseq=blk_disk_sequence(d);
			if(d->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE)RET(EOVERFLOW);
			identity.capacity_bytes=d->capacity*BLOCK_SECTOR_SIZE;
			identity.start_lba=d->partition.start_lba;
			identity.size_lba=d->partition.size_lba;
			identity.partition_number=d->partition.number;
			identity.logical_block_bytes=d->logical_block_size?:BLOCK_SECTOR_SIZE;
			if(d->partition.scheme==BLK_PARTITION_GPT){
				identity.gpt=1;
				memcpy(identity.partition_guid,d->partition.unique_guid,sizeof(identity.partition_guid));
				if(d->parent)memcpy(identity.disk_guid,d->parent->partition.disk_guid,
					sizeof(identity.disk_guid));
				else memcpy(identity.disk_guid,d->partition.disk_guid,sizeof(identity.disk_guid));
			}
			return mm_copy_to_user(mm,value,&identity,sizeof(identity));
		case AUX_BLKCLAIM_RANGE:
			if(!(fo->flags&FILE_WRITE))RET(EBADF);
			if(mm_copy_from_user(mm,&range,value,sizeof(range)))RET(EFAULT);
			return blk_claim_range(d,fo,range.start,range.count);
		case AUX_BLKDOWNGRADE_RANGE:
		case AUX_BLKUPGRADE_RANGE:
			if(!(fo->flags&FILE_WRITE))RET(EBADF);
			if(mm_copy_from_user(mm,&range,value,sizeof(range)))RET(EFAULT);
			return blk_convert_range(d,fo,range.start,range.count,action==AUX_BLKDOWNGRADE_RANGE);
		case AUX_BLKRELEASE_RANGE:
			if(mm_copy_from_user(mm,&range,value,sizeof(range)))RET(EFAULT);
			return blk_release_range_checked(d,fo,range.start,range.count);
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
	bool last=false;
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
		transaction_r=blk_transaction_end_wait(d,fo);
		if(!d->parent)(void)blk_partition_edit(fo,false);
		spinlock_lock(&d->lifetime_lock);
		WARN_ON(!d->openers);
		if(d->openers){
			d->openers--;
			last=!d->openers;
		}
		spinlock_unlock(&d->lifetime_lock);
	}
	if(last&&d->ops&&d->ops->release)d->ops->release(d);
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
	d->openers=0,d->in_flight=0,d->removing=false,d->remove_active=false;
	return 0;
}

void blk_disk_device(gendisk*d,devfs_register_item*item){
	*item=(devfs_register_item){.name=d->name,.type=FILE_BLOCK,.rdev=d->dev,
		.mode=S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,
		.gid=DEVICE_GID_DISK,.ops=&disk_fops,.data=d};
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

int add_disk(gendisk*d){
	int r,partition_result;
	devfs_register_item item;
#ifdef CONFIG_FULL_SELFTEST
	if(d&&(r=__atomic_exchange_n(&block_test_add_disk_error,0,__ATOMIC_ACQ_REL)))return r;
#endif
	if((r=blk_prepare_disk(d)))return r;
	spinlock_init(&d->stat_lock);
	d->stat_io_depth=0,d->stat_read_depth=0,d->stat_write_depth=0;
	d->stat_io_ticks=0,d->stat_time_in_queue=0;
	if((r=blk_disk_stats_publish(d)))return r;
	blk_disk_device(d,&item);
	r=devfs_register_owned(
		item.name,item.type,item.rdev,item.mode,item.ops,item.data,item.uid,item.gid
	);
	if(unlikely(r!=0)){
		blk_disk_stats_unpublish(d);
		return r;
	}
	r=blk_registry_publish(d);
	if(unlikely(r!=0)){
		(void)devfs_unregister(d->name,FILE_BLOCK,d->dev);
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

static int del_disk_internal(gendisk*d,bool notify){
	bool unpublish=false;
	int first_error=0,r=0;
	if(unlikely(!d))RET(EINVAL);
	spinlock_lock(&d->lifetime_lock);
	if(d->remove_active){
		spinlock_unlock(&d->lifetime_lock);
		RET(EBUSY);
	}
	d->remove_active=true;
	spinlock_unlock(&d->lifetime_lock);
	blk_disk_probe_stop(d);
	/* A volume URL access left mounted holds a claim; removal ends it. */
	file_url_forget_disk(d);
	spinlock_lock(&d->lifetime_lock);
	if(d->registered&&(d->openers||d->in_flight||
		(d->parent?blk_range_claimed(d,0,d->capacity):blk_claimed(d)))){
		d->probe_stopped=false;
		completion_reinit(&d->probe_idle);
		d->remove_active=false;
		spinlock_unlock(&d->lifetime_lock);
		if(notify)blk_registry_removing(d);
		RET(EBUSY);
	}
	if(d->registered){
		d->removing=true;
		unpublish=true;
	}
	spinlock_unlock(&d->lifetime_lock);
	/* Partitions own independent devfs entries and lifetime counters. */
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++){
		gendisk*p=d->partitions[i];
		if(!p)continue;
		r=del_disk_internal(p,notify);
		if(!r){
			d->partitions[i]=NULL;
			free(p);
		}
		else if(!first_error)first_error=r;
	}
	if(unpublish){
		r=devfs_unregister(d->name,FILE_BLOCK,d->dev);
		spinlock_lock(&d->lifetime_lock);
		if(!r)d->registered=false;
		else if(r!=EBUSY)d->removing=false;
		spinlock_unlock(&d->lifetime_lock);
		if(r){
			spinlock_lock(&d->lifetime_lock);
			d->remove_active=false;
			spinlock_unlock(&d->lifetime_lock);
			if(first_error)return first_error;
			return r;
		}
	}
	spinlock_lock(&d->lifetime_lock);
	if(!d->registered&&d->removing){
		if(d->openers||d->in_flight)r=EBUSY;
		else d->removing=false,r=0;
	}else if(d->registered&&d->removing)r=EBUSY;
	else if(!d->registered)r=0;
	d->remove_active=false;
	spinlock_unlock(&d->lifetime_lock);
	if(!r)blk_registry_remove(d);
	if(!r&&!first_error)blk_disk_stats_unpublish(d);
	if(!r&&!first_error)blk_disk_identity_put(d);
	if(first_error)return first_error;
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
	if((r=mutex_lock(&root->partition_lock)))return r;
	r=del_disk_internal(d,notify);
	mutex_unlock(&root->partition_lock);
	return r;
}

int del_disk(gendisk*d){
	return del_disk_notify(d,true);
}

int del_disk_no_notify(gendisk*d){
	return del_disk_notify(d,false);
}
