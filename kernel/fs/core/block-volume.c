/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fs.h"
#include"block-volume-private.h"
#include<kernel/fs/block-volume.h>
#include<kernel/storage/block-registry.h>
#include<kernel/time/timer.h>

#define BLOCK_VOLUME_WAIT_MS 1000U

typedef enum block_volume_state{
	BLOCK_VOLUME_BUILDING,
	BLOCK_VOLUME_READY,
	BLOCK_VOLUME_CLOSING,
}block_volume_state;

typedef struct block_volume{
	list node;
	filesystem*fs;
	uint64_t disk_id;
	uint64_t generation;
	uint64_t extra_flags; /* Caller flags, excluding driver-added policy flags. */
	block_volume_state state;
}block_volume;

/* Weak entries and refcount transitions share fs_lock; callbacks/I/O never hold it. */
static list*volumes;
static wait_queue changed=wait_queue_initiator("block-volume");

static block_volume*find_filesystem(filesystem*fs){
	for(list*l=list_first(volumes);l;l=list_next(l)){
		container_val(volume,l,block_volume,node);
		if(volume->fs==fs)return volume;
	}
	return NULL;
}

void filesystem_block_volume_begin_release_locked(filesystem*fs){
	block_volume*volume=find_filesystem(fs);
	if(volume)volume->state=BLOCK_VOLUME_CLOSING;
}

void filesystem_block_volume_end_release(filesystem*fs){
	spinlock_lock(&fs_lock);
	block_volume*volume=find_filesystem(fs);
	if(volume){
		list_obj_strip(&volumes,&volume->node);
		wait_queue_wake_all(&changed);
	}
	spinlock_unlock(&fs_lock);
	free(volume);
}

static void release_source(void*source){
	blk_disk_put(source);
}

static void release_probe_source(void*source){
	blk_disk_probe_put(source);
}

static int attach_root(filesystem*fs,const blk_disk_record*record,bool creator,bool probe,
	file**output){
	/* Consume one filesystem reference, including every failed attach path. */
	file*root=file_new();
	if(!root){
		filesystem_unref(fs);
		return ENOMEM;
	}
	root->fs=fs;
	root->type=FILE_FOLDER;
	root->flags=probe||fs->mount_flags&MS_RDONLY?FILE_READ:FILE_RW;
	int r=fs->drv->fs_mount(fs,root);
	gendisk*disk=fs->source;
	if(!r&&!blk_disk_media_present(disk))r=ENOMEDIUM;
	if(!r&&blk_disk_media_generation(disk)!=record->generation)r=ESTALE;
	if(!r&&!(fs->request_flags&MS_RDONLY)&&!(fs->mount_flags&MS_RDONLY)){
		if(creator){
			r=filesystem_write_gate_check(fs);
		}else if(!__atomic_load_n(&fs->write_admitted,__ATOMIC_ACQUIRE))
			r=EROFS;
	}else if(!r&&!(fs->request_flags&MS_RDONLY)&&(fs->mount_flags&MS_RDONLY)){
		fs->fixed_flags|=MS_RDONLY;
		if(creator){
			if(fs->explicit_rw)r=EROFS;
			else r=filesystem_write_fallback_driver(fs);
		}
	}
	if(!r)root->flags=probe||fs->mount_flags&MS_RDONLY?FILE_READ:FILE_RW;
	if(r){
		file_unref(root);
		return r;
	}
	*output=root;
	return 0;
}

// probe: claim nothing and share with nobody; put is what lets go of the reference to disk this takes over
static int open_volume(
	fs_driver*driver,gendisk*disk,void(*put)(void*),const blk_disk_record*record,
	bool read_only,uint64_t extra_flags,bool probe,file**output
){
	filesystem*candidate=NULL,*selected=NULL;
	block_volume*entry=NULL;
	bool creator=false;
	int r=0;
	uint64_t wanted_flags=(read_only?MS_RDONLY:0)|extra_flags;
	uint64_t deadline=timer_read_milliseconds()+BLOCK_VOLUME_WAIT_MS;
	for(;;){
		bool waiting=false;
		spinlock_lock(&fs_lock);
		for(list*l=list_first(volumes);l;l=list_next(l)){
			container_val(volume,l,block_volume,node);
			if(probe)continue;
			if(volume->disk_id!=record->id||volume->fs->drv->fs_mount!=driver->fs_mount||
			   volume->fs->drv->fs_umount!=driver->fs_umount||
			   volume->extra_flags!=extra_flags)continue;
			if(volume->state==BLOCK_VOLUME_CLOSING){
				waiting=true;
				break;
			}
			if(volume->generation!=record->generation)continue;
			if(read_only&&!(volume->fs->mount_flags&MS_RDONLY)&&!probe){
				r=EROFS;
				break;
			}
			if(!read_only&&(volume->fs->mount_flags&MS_RDONLY)&&
			   (volume->fs->fixed_flags&MS_RDONLY)){
				r=EROFS;
				break;
			}
			if(volume->state==BLOCK_VOLUME_BUILDING||(!read_only&&(volume->fs->mount_flags&MS_RDONLY))){
				waiting=true;
				break;
			}
			selected=volume->fs;
			selected->refcnt++;
			break;
		}
		if(r){
			spinlock_unlock(&fs_lock);
			break;
		}
		if(selected){
			spinlock_unlock(&fs_lock);
			break;
		}
		if(waiting){
			uint64_t now=timer_read_milliseconds();
			if(now>=deadline){
				spinlock_unlock(&fs_lock);
				r=EBUSY;
				break;
			}
			r=wait_queue_wait_guarded_timeout(&changed,&fs_lock,deadline-now);
			spinlock_unlock(&fs_lock);
			if(r){
				if(r==ETIMEDOUT)r=EBUSY;
				break;
			}
			continue;
		}
		if(!candidate){
			spinlock_unlock(&fs_lock);
			candidate=filesystem_new();
			if(!candidate){
				r=ENOMEM;
				break;
			}
			if(!probe&&(entry=zalloc(sizeof(*entry)))==NULL){
				filesystem_unref(candidate);
				candidate=NULL;
				r=ENOMEM;
				break;
			}
			continue;
		}
		candidate->anonymous=true;
		candidate->probe_only=probe;
		candidate->drv=driver;
		candidate->source=disk;
		candidate->source_release=put;
		candidate->dev=record->dev;
		candidate->mount_flags=wanted_flags;
		candidate->request_flags=wanted_flags;
		candidate->explicit_rw=!read_only;
		if(!read_only)strlcpy(candidate->mount_options,"rw",
			sizeof(candidate->mount_options));
		candidate->write_gate_required=fs_driver_writable(driver);
		strlcpy(candidate->name,record->name,sizeof(candidate->name));
		strlcpy(candidate->source_name,record->name,sizeof(candidate->source_name));
		if(!probe){
			entry->fs=candidate;
			entry->disk_id=record->id;
			entry->generation=record->generation;
			entry->extra_flags=extra_flags;
			entry->state=BLOCK_VOLUME_BUILDING;
			list_obj_add(&volumes,&entry->node);
		}
		selected=candidate;
		candidate=NULL;
		entry=NULL;
		creator=true;
		spinlock_unlock(&fs_lock);
		break;
	}
	filesystem_unref(candidate);
	free(entry);
	if(!creator)put(disk);
	if(r)return r;
	r=attach_root(selected,record,creator,probe,output);
	if(!r&&creator&&!probe){
		spinlock_lock(&fs_lock);
		find_filesystem(selected)->state=BLOCK_VOLUME_READY;
		wait_queue_wake_all(&changed);
		spinlock_unlock(&fs_lock);
	}
	return r;
}

int file_open_block_volume_ex(
	fs_driver*driver,uint64_t disk_id,bool read_only,uint64_t mount_flags,file**root
){
	if(!driver||!driver->requires_device||!driver->fs_mount||!root)return EINVAL;
	*root=NULL;
	gendisk*disk=blk_disk_get_by_id(disk_id);
	if(!disk)return ENODEV;
	blk_disk_record record;
	int r=blk_disk_record_get(disk,&record);
	if(!r&&!record.media_present)r=ENOMEDIUM;
	if(r){
		blk_disk_put(disk);
		return r;
	}
	bool want_read=read_only||(mount_flags&MS_RDONLY)||record.read_only;
	if(!want_read&&!fs_driver_writable(driver)){
		blk_disk_put(disk);
		return EROFS;
	}
	return open_volume(driver,disk,release_source,&record,want_read,mount_flags,false,root);
}

int file_open_block_volume(fs_driver*driver,uint64_t disk_id,bool read_only,file**root){
	return file_open_block_volume_ex(driver,disk_id,read_only,0,root);
}

static int open_unclaimed(fs_driver*driver,gendisk*disk,void(*put)(void*),file**root){
	if(!disk)return ENODEV;
	blk_disk_record record;
	int r=blk_disk_record_get(disk,&record);
	if(!r&&!record.media_present)r=ENOMEDIUM;
	if(r){
		put(disk);
		return r;
	}
	return open_volume(driver,disk,put,&record,true,0,true,root);
}

int file_probe_block_volume(fs_driver*driver,uint64_t disk_id,file**root){
	if(!driver||!driver->requires_device||!driver->fs_mount||!root)return EINVAL;
	*root=NULL;
	return open_unclaimed(driver,blk_disk_probe_get_by_id(disk_id),release_probe_source,root);
}

int file_view_block_volume(fs_driver*driver,uint64_t disk_id,file**root){
	if(!driver||!driver->requires_device||!driver->fs_mount||!root)return EINVAL;
	*root=NULL;
	return open_unclaimed(driver,blk_disk_get_by_id(disk_id),release_source,root);
}
