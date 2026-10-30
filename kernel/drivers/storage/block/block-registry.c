/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"block-registry-private.h"
#include<kernel/core/kernel.h>

static list*block_disks;
static spinlock block_disks_lock=spinlock_initiator;
static uint64_t next_disk_id=1;
static uint64_t next_diskseq=1;
static uint64_t registry_generation;

typedef enum blk_registry_match{
	BLK_REGISTRY_NAME,
	BLK_REGISTRY_PART_LABEL,
	BLK_REGISTRY_ID,
	BLK_REGISTRY_DEV,
}blk_registry_match;

typedef enum blk_registry_change{
	BLK_REGISTRY_MEDIA_CHANGE,
	BLK_REGISTRY_POLICY_CHANGE,
}blk_registry_change;

static void notify_observers(uint64_t generation){
	FOREACH_INITDATA(INITDATA_BLOCK_OBSERVER,item){
		blk_registry_observer observer=(blk_registry_observer)item.data->value;
		if(observer)observer(generation);
	}
}

static bool disk_available(gendisk*disk){
	for(gendisk*at=disk;at;at=at->parent){
		bool available;
		spinlock_lock(&at->lifetime_lock);
		available=at->registered&&!at->removing;
		spinlock_unlock(&at->lifetime_lock);
		if(!available)return false;
	}
	return true;
}

static bool pin_disk(gendisk*disk,bool probe){
	bool pinned=false;
	if(disk->parent&&!pin_disk(disk->parent,probe))return false;
	spinlock_lock(&disk->lifetime_lock);
	if(disk->registered&&!disk->removing&&disk->openers<UINT_MAX&&
		(!probe||!disk->probe_stopped)){
		disk->openers++;
		if(probe)disk->probe_users++;
		pinned=true;
	}
	spinlock_unlock(&disk->lifetime_lock);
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
			case BLK_REGISTRY_PART_LABEL:matches=!strcmp(disk->part_label,text);break;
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

gendisk*blk_disk_get_by_name(const char*name){
	return get_matching(BLK_REGISTRY_NAME,name,0,false);
}

gendisk*blk_disk_get_by_partlabel(const char*label){
	return get_matching(BLK_REGISTRY_PART_LABEL,label,0,false);
}

gendisk*blk_disk_get_by_id(uint64_t id){
	if(!id)return NULL;
	return get_matching(BLK_REGISTRY_ID,NULL,id,false);
}

gendisk*blk_disk_probe_get_by_id(uint64_t id){
	if(!id)return NULL;
	return get_matching(BLK_REGISTRY_ID,NULL,id,true);
}

void blk_disk_probe_put(gendisk*disk){
	while(disk){
		gendisk*parent=disk->parent;
		spinlock_lock(&disk->lifetime_lock);
		WARN_ON(!disk->probe_users||!disk->openers);
		disk->probe_users--,disk->openers--;
		if(disk->probe_stopped&&!disk->probe_users)complete_all(&disk->probe_idle);
		spinlock_unlock(&disk->lifetime_lock);
		disk=parent;
	}
}

void blk_disk_probe_stop(gendisk*disk){
	bool busy;
	spinlock_lock(&disk->lifetime_lock);
	disk->probe_stopped=true;
	busy=disk->probe_users!=0;
	spinlock_unlock(&disk->lifetime_lock);
	if(busy)while(wait_for_completion(&disk->probe_idle)!=0)task_yield();
}

gendisk*blk_disk_get_by_dev(dev_t dev){
	return get_matching(BLK_REGISTRY_DEV,NULL,(uint64_t)dev,false);
}

void blk_disk_put(gendisk*disk){
	while(disk){
		gendisk*parent=disk->parent;
		spinlock_lock(&disk->lifetime_lock);
		WARN_ON(!disk->openers);
		if(disk->openers)disk->openers--;
		spinlock_unlock(&disk->lifetime_lock);
		disk=parent;
	}
}

bool blk_disk_read_only(gendisk*disk){
	for(gendisk*at=disk;at;at=at->parent){
		bool read_only;
		spinlock_lock(&at->lifetime_lock);
		read_only=at->read_only||at->hardware_read_only;
		spinlock_unlock(&at->lifetime_lock);
		if(read_only)return true;
	}
	return false;
}

bool blk_disk_media_present(gendisk*disk){
	if(!disk)return false;
	for(gendisk*at=disk;at;at=at->parent){
		bool present;
		spinlock_lock(&at->lifetime_lock);
		present=!at->no_media;
		spinlock_unlock(&at->lifetime_lock);
		if(!present)return false;
	}
	return true;
}

uint64_t blk_disk_media_generation(gendisk*disk){
	uint64_t generation=0;
	for(gendisk*at=disk;at;at=at->parent){
		spinlock_lock(&at->lifetime_lock);
		generation=MAX(generation,at->media_generation);
		spinlock_unlock(&at->lifetime_lock);
	}
	return generation;
}

uint64_t blk_disk_sequence(gendisk*disk){
	uint64_t sequence;
	if(!disk)return 0;
	while(disk->parent)disk=disk->parent;
	spinlock_lock(&disk->lifetime_lock);
	sequence=disk->diskseq;
	spinlock_unlock(&disk->lifetime_lock);
	return sequence;
}

static void record_locked(gendisk*disk,blk_disk_record*record){
	memzero(record,sizeof(*record));
	spinlock_lock(&disk->lifetime_lock);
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
	record->removable=disk->removable;
	record->write_caching=disk->write_caching;
	record->partition=disk->partition;
	record->read_bytes=disk->read_bytes;
	record->write_bytes=disk->write_bytes;
	record->read_ops=disk->read_ops;
	record->write_ops=disk->write_ops;
	record->errors=disk->errors;
	if(disk->identity)record->identity=*disk->identity;
	if(disk->ops&&disk->ops->submit)record->capabilities|=BLK_DISK_CAP_READ|BLK_DISK_CAP_WRITE;
	if(disk->ops&&disk->ops->flush)record->capabilities|=BLK_DISK_CAP_FLUSH;
	if(disk->ops&&disk->ops->reset)record->capabilities|=BLK_DISK_CAP_RESET;
	if(disk->physical_block_size)record->capabilities|=BLK_DISK_CAP_PHYSICAL_GEOMETRY;
	spinlock_unlock(&disk->lifetime_lock);
	record->diskseq=blk_disk_sequence(disk);
	record->generation=blk_disk_media_generation(disk);
	record->read_only=blk_disk_read_only(disk);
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

int blk_registry_snapshot(blk_disk_record*records,size_t capacity,size_t*written,size_t*total){
	size_t count=0,used=0;
	list*entry;
	if(!written||!total||(!records&&capacity))RET(EINVAL);
	spinlock_lock(&block_disks_lock);
	for(entry=list_first(block_disks);entry;entry=list_next(entry)){
		gendisk*disk=container_of(entry,gendisk,registry_node);
		if(!disk_available(disk))continue;
		if(used<capacity)record_locked(disk,&records[used++]);
		count++;
	}
	spinlock_unlock(&block_disks_lock);
	*written=used;
	*total=count;
	return 0;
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
		spinlock_lock(&disk->lifetime_lock);
		disk->registry_id=next_disk_id++;
		disk->diskseq=disk->parent?blk_disk_sequence(disk->parent):next_diskseq++;
		disk->media_generation=++registry_generation;
		disk->registry_registered=true;
		disk->registered=true;
		generation=registry_generation;
		spinlock_unlock(&disk->lifetime_lock);
	}
	spinlock_unlock(&block_disks_lock);
	if(generation)notify_observers(generation);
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
	if(generation)notify_observers(generation);
}

static void disk_notify(gendisk*disk,blk_registry_change change){
	uint64_t generation=0;
	if(!disk)return;
	spinlock_lock(&block_disks_lock);
	if(disk->registry_registered&&disk_available(disk)){
		if(change==BLK_REGISTRY_MEDIA_CHANGE&&!next_diskseq){
			spinlock_unlock(&block_disks_lock);
			return;
		}
		if(registry_generation!=UINT64_MAX)registry_generation++;
		if(change==BLK_REGISTRY_MEDIA_CHANGE){
			gendisk*whole=disk;
			while(whole->parent)whole=whole->parent;
			spinlock_lock(&whole->lifetime_lock);
			whole->diskseq=next_diskseq++;
			spinlock_unlock(&whole->lifetime_lock);
			spinlock_lock(&disk->lifetime_lock);
			disk->media_generation=registry_generation;
			spinlock_unlock(&disk->lifetime_lock);
		}
		generation=registry_generation;
	}
	spinlock_unlock(&block_disks_lock);
	if(generation)notify_observers(generation);
}

void blk_disk_notify_change(gendisk*disk){
	disk_notify(disk,BLK_REGISTRY_MEDIA_CHANGE);
}

void blk_disk_notify_policy_change(gendisk*disk){
	disk_notify(disk,BLK_REGISTRY_POLICY_CHANGE);
}
