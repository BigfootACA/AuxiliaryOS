/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-registry-private.h"
#include"block-partition-private.h"
#include<kernel/core/board-serial.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/fs/buffer.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/workqueue.h>
#include<stdio.h>
#include<stdlib.h>
#ifdef CONFIG_SELFTEST
#include<kernel/tests/selftest.h>
#endif

static list*block_disks;
static spinlock block_disks_lock=spinlock_initiator;
static mutex block_media_lock=mutex_initiator("block-media");
static uint64_t next_disk_id=1;
static uint64_t next_diskseq=1;
static uint64_t registry_generation;
#ifdef CONFIG_FULL_SELFTEST
static blk_registry_snapshot_test_hook snapshot_test_hook;
static void*snapshot_test_context;
static void(*block_test_put_hook)(gendisk*);

void blk_registry_test_set_snapshot_hook(blk_registry_snapshot_test_hook hook,void*context){
	snapshot_test_context=context;
	__atomic_store_n(&snapshot_test_hook,hook,__ATOMIC_RELEASE);
}

void blk_test_set_put_hook(void(*hook)(gendisk*)){
	__atomic_store_n(&block_test_put_hook,hook,__ATOMIC_RELEASE);
}
#endif

typedef enum blk_registry_match{
	BLK_REGISTRY_NAME,
	BLK_REGISTRY_PART_LABEL,
	BLK_REGISTRY_ID,
	BLK_REGISTRY_DEV,
}blk_registry_match;

static void notify_observers(uint64_t generation,uint64_t id,blk_registry_event event){
	FOREACH_INITDATA(INITDATA_BLOCK_OBSERVER,item){
		blk_registry_observer observer=(blk_registry_observer)item.data->value;
		if(observer)observer(generation,id,event);
	}
}

static bool disk_available(gendisk*disk){
	for(gendisk*at=disk;at;at=at->parent){
		bool available;
		uintn_t flags=spinlock_lock_irqsave(&at->lifetime_lock);
		available=at->registered&&!at->removing;
		spinlock_unlock_irqrestore(&at->lifetime_lock,flags);
		if(!available)return false;
	}
	return true;
}

static bool pin_disk(gendisk*disk,bool probe){
	bool pinned=false;
	if(disk->parent&&!pin_disk(disk->parent,probe))return false;
	uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	if(disk->registered&&!disk->removing&&disk->openers<UINT_MAX&&
		(!probe||!disk->probe_stopped)){
		disk->openers++;
		if(probe)disk->probe_users++;
		pinned=true;
	}
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	if(!pinned&&disk->parent){
		if(probe)blk_disk_probe_put(disk->parent);
		else blk_disk_put(disk->parent);
	}
	return pinned;
}

static gendisk*get_matching(blk_registry_match match,const char*text,uint64_t value,bool probe){
	gendisk*found=NULL;
	bool ambiguous=false;
	list*entry;
	if((match==BLK_REGISTRY_NAME||match==BLK_REGISTRY_PART_LABEL)&&(!text||!text[0]))return NULL;
	spinlock_lock(&block_disks_lock);
	for(entry=list_first(block_disks);entry;entry=list_next(entry)){
		gendisk*disk=container_of(entry,gendisk,registry_node);
		bool matches=false;
		switch(match){
			case BLK_REGISTRY_NAME:matches=!strcmp(disk->name,text);break;
			/* Partitions and labelled whole disks such as dm-N; an unlabelled disk never matches. */
			case BLK_REGISTRY_PART_LABEL:
				uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
				matches=!strcmp(disk->part_label,text);
				spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
				break;
			case BLK_REGISTRY_ID:matches=disk->registry_id==value;break;
			case BLK_REGISTRY_DEV:matches=disk->dev==(dev_t)value;break;
		}
		if(!matches||!disk_available(disk))continue;
		if(found&&match==BLK_REGISTRY_DEV){
			ambiguous=true;
			break;
		}
		found=disk;
		if(match!=BLK_REGISTRY_DEV)break;
	}
	if(ambiguous||!found||!pin_disk(found,probe))found=NULL;
	spinlock_unlock(&block_disks_lock);
	return found;
}

bool blk_dev_is_removed(dev_t dev){
	bool removed=true;
	list*entry;
	spinlock_lock(&block_disks_lock);
	for(entry=list_first(block_disks);removed&&entry;entry=list_next(entry)){
		gendisk*disk=container_of(entry,gendisk,registry_node);
		if(disk->dev==dev&&disk_available(disk))removed=false;
	}
	spinlock_unlock(&block_disks_lock);
	return removed;
}

gendisk*blk_disk_get_by_name(const char*name){
	return get_matching(BLK_REGISTRY_NAME,name,0,false);
}

gendisk*blk_disk_get_by_partlabel(const char*label){
	return get_matching(BLK_REGISTRY_PART_LABEL,label,0,false);
}

int blk_partlabel_slot_candidates(
	const char*base,char*active,size_t active_size,char*alternate,size_t alternate_size
){
	const char*boot;
	char other;
	size_t length;
	int written;
	if(!base||!base[0]||!active||!active_size||!alternate||!alternate_size)return EINVAL;
	length=strlen(base);
	if(length>=2U&&base[length-2U]=='_'&&(base[length-1U]=='a'||base[length-1U]=='b'))
		return EINVAL;
	boot=board_slot_suffix();
	if(!boot[0])boot="_a";
	if(boot[0]!='_'||(boot[1]!='a'&&boot[1]!='b')||boot[2])return EINVAL;
	written=snprintf(active,active_size,"%s%s",base,boot);
	if(written<0||(size_t)written>=active_size)return ENAMETOOLONG;
	other=boot[1]=='a'?'b':'a';
	written=snprintf(alternate,alternate_size,"%s_%c",base,other);
	if(written<0||(size_t)written>=alternate_size)return ENAMETOOLONG;
	return 0;
}

gendisk*blk_disk_get_by_id(uint64_t id){
	if(!id)return NULL;
	return get_matching(BLK_REGISTRY_ID,NULL,id,false);
}

gendisk*blk_disk_get(gendisk*disk){
	bool pinned=false;
	if(!disk)return NULL;
	spinlock_lock(&block_disks_lock);
	if(disk_available(disk)&&pin_disk(disk,false))pinned=true;
	spinlock_unlock(&block_disks_lock);
	return pinned?disk:NULL;
}

void blk_disk_bump_partition_generation(gendisk*disk){
	if(!disk)return;
	uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	if(disk->partition_generation!=UINT64_MAX)disk->partition_generation++;
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
}

gendisk*blk_disk_probe_get_by_id(uint64_t id){
	if(!id)return NULL;
	return get_matching(BLK_REGISTRY_ID,NULL,id,true);
}

void blk_disk_probe_put(gendisk*disk){
	while(disk){
		gendisk*parent=disk->parent;
		uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
		WARN_ON(!disk->probe_users||!disk->openers);
		disk->probe_users--,disk->openers--;
		if(disk->probe_stopped&&!disk->probe_users)complete_all(&disk->probe_idle);
		if(disk->release_last)blk_disk_retry_release_locked(disk);
		spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
		disk=parent;
	}
}

void blk_disk_probe_stop(gendisk*disk){
	bool busy;
	uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	disk->probe_stopped=true;
	busy=disk->probe_users!=0;
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
#ifdef CONFIG_SELFTEST
	if(busy){
		selftest_wait wait=selftest_wait_begin("block probe stop",__FILE__,__LINE__);
		for(;;){
			int r=wait_for_completion_timeout(&disk->probe_idle,100U);
			if(!r)break;
			selftest_wait_check(&wait,true,"probe completion r=%d",r);
			if(r!=ETIMEDOUT)task_yield();
		}
	}
#else
	if(busy)while(wait_for_completion(&disk->probe_idle)!=0)task_yield();
#endif
}

/* Undo a stop when the disk stays; probes refused meanwhile look again at the event. */
void blk_disk_probe_resume(gendisk*disk){
	uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	disk->probe_stopped=false;
	completion_reinit(&disk->probe_idle);
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	blk_disk_notify_policy_change(disk);
}

gendisk*blk_disk_get_by_dev(dev_t dev){
	return get_matching(BLK_REGISTRY_DEV,NULL,(uint64_t)dev,false);
}

void blk_disk_put(gendisk*disk){
	while(disk){
		gendisk*parent=disk->parent;
		uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
		WARN_ON(!disk->openers);
		if(disk->openers)disk->openers--;
		if(disk->release_last)blk_disk_retry_release_locked(disk);
		spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
#ifdef CONFIG_FULL_SELFTEST
		if(unlikely(block_test_put_hook))block_test_put_hook(disk);
#endif
		disk=parent;
	}
}

bool blk_disk_read_only(gendisk*disk){
	for(gendisk*at=disk;at;at=at->parent){
		bool read_only;
		if(at->readonly_policy&&blk_readonly_window_disk_open(at->readonly_policy,disk))continue;
		uintn_t flags=spinlock_lock_irqsave(&at->lifetime_lock);
		read_only=at->read_only||at->hardware_read_only;
		spinlock_unlock_irqrestore(&at->lifetime_lock,flags);
		if(read_only)return true;
	}
	return false;
}

bool blk_disk_is_registered(gendisk*disk){
	bool found=false;
	if(!disk)return false;
	spinlock_lock(&block_disks_lock);
	for(list*entry=list_first(block_disks);entry;entry=list_next(entry)){
		gendisk*current=container_of(entry,gendisk,registry_node);
		if(current==disk){
			found=disk_available(current);
			break;
		}
	}
	spinlock_unlock(&block_disks_lock);
	return found;
}

bool blk_disk_private_copy(gendisk*disk){
	if(!disk)return false;
	for(gendisk*at=disk;at;at=at->parent){
		bool private_copy;
		spinlock_lock(&at->lifetime_lock);
		private_copy=at->private_copy;
		spinlock_unlock(&at->lifetime_lock);
		if(private_copy)return true;
	}
	return false;
}

bool blk_disk_media_present(gendisk*disk){
	if(!disk)return false;
	for(gendisk*at=disk;at;at=at->parent){
		bool present;
		uintn_t flags=spinlock_lock_irqsave(&at->lifetime_lock);
		present=!at->no_media;
		spinlock_unlock_irqrestore(&at->lifetime_lock,flags);
		if(!present)return false;
	}
	return true;
}

bool blk_disk_is_gone(gendisk*disk){
	for(gendisk*at=disk;at;at=at->parent)
		if(__atomic_load_n(&at->gone,__ATOMIC_ACQUIRE))return true;
	return false;
}

gendisk*blk_disk_get_by_file(file*f){
	if(!f)return NULL;
	if(f->type==FILE_BLOCK)return blk_disk_get_by_dev(f->rdev);
	return f->fs?blk_disk_get_by_dev(f->fs->dev):NULL;
}

/* Marks the stacked disks whose lower layer went away, which may sleep. */
static void stacked_gone(work_struct*work){
	blk_disk_record*records;
	size_t total=0,written=0;
	(void)work;
	(void)blk_registry_snapshot(NULL,0,&written,&total);
	if(!total||!(records=calloc(total,sizeof(*records))))return;
	written=0;
	(void)blk_registry_snapshot(records,total,&written,&total);
	for(size_t i=0;i<written;i++){
		gendisk*disk=blk_disk_get_by_id(records[i].id);
		if(!disk)continue;
		if(!blk_disk_is_gone(disk)&&disk->ops&&disk->ops->lower_gone&&disk->ops->lower_gone(disk))
			blk_disk_gone(disk);
		blk_disk_put(disk);
	}
	free(records);
}
static DECLARE_WORK(stacked_gone_work,stacked_gone);

void blk_disk_gone(gendisk*disk){
	unsigned dirty;
	uintn_t flags;
	if(!disk)return;
	flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	if(disk->gone){
		spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
		return;
	}
	disk->no_media=true;
	__atomic_store_n(&disk->gone,true,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	if((dirty=buffer_dirty_count(disk)))
		log_warn("%s: device gone, discarding %u dirty metadata blocks",disk->name,dirty);
	buffer_release_retry(disk);
	(void)schedule_work(&stacked_gone_work);
}

uint64_t blk_disk_media_generation(gendisk*disk){
	uint64_t generation=0;
	for(gendisk*at=disk;at;at=at->parent){
		uintn_t flags=spinlock_lock_irqsave(&at->lifetime_lock);
		generation=MAX(generation,at->media_generation);
		spinlock_unlock_irqrestore(&at->lifetime_lock,flags);
	}
	return generation;
}

uint64_t blk_disk_sequence(gendisk*disk){
	uint64_t sequence;
	if(!disk)return 0;
	while(disk->parent)disk=disk->parent;
	uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	sequence=disk->diskseq;
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	return sequence;
}

static gendisk*media_owner(gendisk*disk){
	while(disk->parent)disk=disk->parent;
	return disk;
}

int blk_disk_media_read_lock(gendisk*disk,uint64_t generation){
	if(!disk)return EINVAL;
	struct rw_semaphore*sem=&media_owner(disk)->media_lock;
	int r=down_read(sem);
	if(r)return r;
	if(!blk_disk_media_present(disk))r=ENOMEDIUM;
	else if(blk_disk_media_generation(disk)!=generation)r=ESTALE;
	if(r)up_read(sem);
	return r;
}

void blk_disk_media_read_unlock(gendisk*disk){
	up_read(&media_owner(disk)->media_lock);
}

static void record_locked(gendisk*disk,blk_disk_record*record){
	memzero(record,sizeof(*record));
	uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	record->id=disk->registry_id;
	record->parent_id=disk->parent?disk->parent->registry_id:0;
	record->generation=disk->media_generation;
	record->dev=disk->dev;
	strlcpy(record->name,disk->name,sizeof(record->name));
	strlcpy(record->part_label,disk->part_label,sizeof(record->part_label));
	record->capacity=disk->capacity;
	record->start_sector=disk->start_sector;
	record->logical_block_size=disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	record->physical_block_size=disk->physical_block_size;
	record->io_align=disk->io_align;
	record->minimum_io_size=disk->minimum_io_size;
	record->optimal_io_size=disk->optimal_io_size;
	record->alignment_offset=disk->alignment_offset;
	record->max_discard_sectors=disk->max_discard_sectors;
	record->discard_granularity=disk->discard_granularity;
	record->max_secure_erase_sectors=disk->max_secure_erase_sectors;
	record->secure_erase_granularity=disk->secure_erase_granularity;
	record->discard_zeroes=disk->discard_zeroes;
	record->removable=disk->removable;
	record->write_caching=disk->write_caching;
	record->protection_valid=disk->protection_valid;
	record->write_protected=disk->write_protected;
	record->boot_lun_valid=disk->boot_lun_valid;
	record->boot_lun_enabled=disk->boot_lun_enabled;
	record->boot_lun=disk->boot_lun;
		record->ufs_device_descriptor_crc = disk->ufs_device_descriptor_crc;
		record->ufs_unit_descriptor_crc = disk->ufs_unit_descriptor_crc;
	record->lun_valid=disk->lun_valid;
	record->lun=disk->lun;
	record->partition=disk->partition;
	record->read_bytes=disk->read_bytes;
	record->write_bytes=disk->write_bytes;
	record->read_ops=disk->read_ops;
	record->write_ops=disk->write_ops;
	record->errors=disk->errors;
	if(disk->identity)record->identity=*disk->identity;
	if(disk->ops&&disk->ops->submit)record->capabilities|=BLK_DISK_CAP_READ|BLK_DISK_CAP_WRITE;
	if(blk_flush_supported(disk))record->capabilities|=BLK_DISK_CAP_FLUSH;
	if(disk->ops&&disk->ops->reset)record->capabilities|=BLK_DISK_CAP_RESET;
	if(disk->physical_block_size)record->capabilities|=BLK_DISK_CAP_PHYSICAL_GEOMETRY;
	if(disk->max_discard_sectors)record->capabilities|=BLK_DISK_CAP_DISCARD;
	if(disk->max_secure_erase_sectors)record->capabilities|=BLK_DISK_CAP_SECURE_ERASE;
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	record->diskseq=blk_disk_sequence(disk);
	record->generation=blk_disk_media_generation(disk);
	record->read_only=blk_disk_read_only(disk);
	record->private_copy=blk_disk_private_copy(disk);
	record->media_present=blk_disk_media_present(disk);
	if(record->read_only)record->capabilities&=~BLK_DISK_CAP_WRITE;
}

int blk_disk_record_get(gendisk*disk,blk_disk_record*record){
	int r=0;
	if(!disk||!record)RET(EINVAL);
	spinlock_lock(&block_disks_lock);
	if(!disk->registry_registered||!disk_available(disk))r=ENODEV;
	else record_locked(disk,record);
	spinlock_unlock(&block_disks_lock);
	return r;
}

/* Copies the record without opening the disk, so it never looks busy because of it. */
int blk_disk_record_get_by_id(uint64_t id,blk_disk_record*record){
	int r=ENODEV;
	if(!id||!record)RET(EINVAL);
	spinlock_lock(&block_disks_lock);
	for(list*entry=list_first(block_disks);entry;entry=list_next(entry)){
		gendisk*disk=container_of(entry,gendisk,registry_node);
		if(disk->registry_id!=id)continue;
		if(disk->registry_registered&&disk_available(disk)){
			record_locked(disk,record);
			r=0;
		}
		break;
	}
	spinlock_unlock(&block_disks_lock);
	return r;
}

static int snapshot(uint64_t id,uint64_t generation,blk_disk_record*records,size_t capacity,size_t*written,size_t*total){
	size_t count=0,used=0;
	list*entry;
	if(!written||!total||(!records&&capacity))RET(EINVAL);
	spinlock_lock(&block_disks_lock);
	for(entry=list_first(block_disks);entry;entry=list_next(entry)){
		gendisk*disk=container_of(entry,gendisk,registry_node);
		if(id){
			gendisk*root=disk->parent?:disk;
			if(root->registry_id!=id)continue;
				uintn_t flags=spinlock_lock_irqsave(&root->lifetime_lock);
			bool allowed=root->media_generation==generation&&!root->no_media&&(root->read_only||root->hardware_read_only);
				spinlock_unlock_irqrestore(&root->lifetime_lock,flags);
			if(!allowed)continue;
		}
		if(!disk_available(disk))continue;
		if(used<capacity)record_locked(disk,&records[used++]);
		count++;
	}
	spinlock_unlock(&block_disks_lock);
	*written=used;
	*total=count;
#ifdef CONFIG_FULL_SELFTEST
	blk_registry_snapshot_test_hook hook=__atomic_exchange_n(
		&snapshot_test_hook,NULL,__ATOMIC_ACQ_REL
	);
	if(hook)hook(snapshot_test_context);
#endif
	return 0;
}

int blk_registry_snapshot(blk_disk_record*records,size_t capacity,size_t*written,size_t*total){
	return snapshot(0,0,records,capacity,written,total);
}

int blk_disk_tree_snapshot(uint64_t id,uint64_t generation,blk_disk_record*records,size_t capacity,size_t*written,size_t*total){
	if(!id||!generation)RET(EINVAL);
	return snapshot(id,generation,records,capacity,written,total);
}

uint64_t blk_registry_generation(void){
	uint64_t generation;
	spinlock_lock(&block_disks_lock);
	generation=registry_generation;
	spinlock_unlock(&block_disks_lock);
	return generation;
}

int blk_registry_publish(gendisk*disk){
	uint64_t generation=0;
	int r;
	spinlock_lock(&block_disks_lock);
	if(!next_disk_id||(!disk->parent&&!next_diskseq)||registry_generation==UINT64_MAX)r=EOVERFLOW;
	else r=list_obj_insert(&block_disks,&disk->registry_node);
	if(!r){
		uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
		disk->registry_id=next_disk_id++;
		disk->diskseq=disk->parent?blk_disk_sequence(disk->parent):next_diskseq++;
		disk->media_generation=++registry_generation;
		disk->registry_registered=true;
		disk->registered=true;
		generation=registry_generation;
		spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	}
	spinlock_unlock(&block_disks_lock);
	if(generation)notify_observers(generation,disk->registry_id,BLK_DISK_ADDED);
	return r;
}

void blk_registry_remove(gendisk*disk){
	uint64_t generation=0;
	spinlock_lock(&block_disks_lock);
	if(disk->registry_registered){
		list_obj_strip(&block_disks,&disk->registry_node);
		disk->registry_registered=false;
		if(registry_generation!=UINT64_MAX)registry_generation++;
		generation=registry_generation;
	}
	spinlock_unlock(&block_disks_lock);
	if(generation)notify_observers(generation,disk->registry_id,BLK_DISK_REMOVED);
}

#ifdef CONFIG_FULL_SELFTEST
int blk_disk_test_publish(gendisk*disk){
	int r;
	if(!disk||disk->registered||disk->registry_registered||!disk->name[0]||
		!disk->capacity||!disk->queue||!disk->ops||!disk->ops->submit)RET(EINVAL);
	if((r=blk_prepare_disk(disk)))return r;
	spinlock_init(&disk->stat_lock);
	disk->stat_io_depth=0,disk->stat_read_depth=0,disk->stat_write_depth=0;
	disk->stat_io_ticks=0,disk->stat_time_in_queue=0;
	if((r=blk_disk_stats_publish(disk)))return r;
	if((r=blk_registry_publish(disk)))blk_disk_stats_unpublish(disk);
	return r;
}

int blk_disk_test_unpublish(gendisk*disk){
	bool busy;
	if(!disk)RET(EINVAL);
	spinlock_lock(&disk->lifetime_lock);
	busy=disk->openers||disk->in_flight;
	spinlock_unlock(&disk->lifetime_lock);
	if(busy||blk_claimed(disk))RET(EBUSY);
	blk_registry_remove(disk);
	spinlock_lock(&disk->lifetime_lock);
	disk->registered=false;
	spinlock_unlock(&disk->lifetime_lock);
	blk_disk_stats_unpublish(disk);
	return 0;
}
#endif

int blk_registry_prepare_partitions(gendisk*const*parts,size_t count){
	int r=0;
	spinlock_lock(&block_disks_lock);
	if(count&&(!next_disk_id||count-1>UINT64_MAX-next_disk_id))r=EOVERFLOW;
	else for(size_t i=0;i<count;i++)parts[i]->registry_id=next_disk_id++;
	spinlock_unlock(&block_disks_lock);
	return r;
}

void blk_registry_replace_partitions(gendisk*const*old,size_t count,
	gendisk*const*parts,size_t added){
	spinlock_lock(&block_disks_lock);
	if(registry_generation!=UINT64_MAX)registry_generation++;
	for(size_t i=0;i<count;i++){
		gendisk*disk=old[i];
		list_obj_strip(&block_disks,&disk->registry_node);
		uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
		disk->registry_registered=disk->registered=false;
		spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	}
	for(size_t i=0;i<added;i++){
		gendisk*disk=parts[i];
		list_obj_insert(&block_disks,&disk->registry_node);
		uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
		disk->diskseq=blk_disk_sequence(disk->parent);
		disk->media_generation=registry_generation;
		disk->registry_registered=disk->registered=true;
		spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	}
	spinlock_unlock(&block_disks_lock);
}

static void disk_notify(gendisk*disk,blk_registry_event event){
	uint64_t generation=0;
	if(!disk)return;
	gendisk*whole=media_owner(disk);
	bool media=event==BLK_DISK_MEDIA_CHANGED;
	if(media){
		blk_disk_media_transaction_begin(disk);
		if(down_write(&whole->media_lock)){
			blk_disk_media_transaction_end(disk);
			return;
		}
	}
	spinlock_lock(&block_disks_lock);
	/* REMOVING asks holders to let go, so a removal already under way must still send it. */
	if(disk->registry_registered&&(event==BLK_DISK_REMOVING||disk_available(disk))){
		if(media&&!next_diskseq)goto out;
		if(registry_generation!=UINT64_MAX)registry_generation++;
		if(media){
			uintn_t whole_flags=spinlock_lock_irqsave(&whole->lifetime_lock);
			whole->diskseq=next_diskseq++;
			spinlock_unlock_irqrestore(&whole->lifetime_lock,whole_flags);
			uintn_t disk_flags=spinlock_lock_irqsave(&disk->lifetime_lock);
			disk->media_generation=registry_generation;
			spinlock_unlock_irqrestore(&disk->lifetime_lock,disk_flags);
		}
		generation=registry_generation;
	}
out:
	spinlock_unlock(&block_disks_lock);
	if(media){
		up_write(&whole->media_lock);
		blk_disk_media_transaction_end(disk);
	}
	if(generation)notify_observers(generation,disk->registry_id,event);
}

void blk_registry_removing(gendisk*disk){
	disk_notify(disk,BLK_DISK_REMOVING);
}

void blk_disk_media_transaction_begin(gendisk*disk){
	(void)disk;
	mutex_lock_uninterruptible(&block_media_lock);
}

void blk_disk_media_transaction_end(gendisk*disk){
	(void)disk;
	mutex_unlock(&block_media_lock);
}

void blk_disk_notify_change(gendisk*disk){
	disk_notify(disk,BLK_DISK_MEDIA_CHANGED);
}

void blk_disk_notify_policy_change(gendisk*disk){
	disk_notify(disk,BLK_DISK_POLICY_CHANGED);
}
