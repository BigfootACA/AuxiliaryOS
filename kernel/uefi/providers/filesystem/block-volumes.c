/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"filesystem-private.h"
#include<kernel/fs/block-volume.h>
#include<kernel/task/handoff.h>
#include"../boot-media.h"
#include"../discovery.h"

int efi_file_open_block(fs_driver*driver,uint64_t disk_id,bool probe,file**output){
	if(!driver||!driver->fs_mount)return ENOTSUP;
	return probe?file_probe_block_volume(driver,disk_id,output):
		file_open_block_volume(driver,disk_id,false,output);
}

static bool volume_for_disk(efi_domain*domain,efi_file_state*state,const blk_disk_record*record){
	bool found=false;
	for(list*l=list_first(state->volumes);l;l=list_next(l)){
		container_val(volume,l,efi_file_volume,node);
		if(volume->disk_id!=record->id||!volume->present)continue;
		if(volume->media_generation!=record->generation)efi_file_retire_volume(domain,volume);
		else found=true;
	}
	return found;
}

/*
 * *again is set to what stopped a disk from being identified, when that may pass
 * by itself. No media is among them: not every driver reports the insertion.
 */
static int probe_volume(const blk_disk_record*record,fs_driver**matched,int*again){
	size_t written=0,total=0;
	int r=fs_driver_snapshot(NULL,0,&written,&total);
	if(r)return r;
	if(total>SIZE_MAX/sizeof(fs_driver*))return EOVERFLOW;
	fs_driver**drivers=total?calloc(total,sizeof(*drivers)):NULL;
	if(total&&!drivers)return ENOMEM;
	r=fs_driver_snapshot(drivers,total,&written,&total);
	if(r||written<total){
		free(drivers);
		return r?:EAGAIN;
	}
	*matched=NULL;
	for(size_t i=0;i<written;i++){
		fs_driver*driver=drivers[i];
		if(!driver->requires_device||!driver->fs_mount||!driver->fs_probe)continue;
		bool alias=false;
		for(size_t j=0;j<i;j++)if(drivers[j]->fs_mount==driver->fs_mount)alias=true;
		if(alias)continue;
		/*
		 * Looking at a disk to find out what is on it is a probe, not
		 * a use: the disk is being read, not being worked on. A probe
		 * delays a removal until it is done; it does not keep the disk
		 * from being removed, the way an open handle does.
		 */
		gendisk*disk=blk_disk_probe_get_by_id(record->id);
		/* Gone, or being removed: whatever changes that raises a block event. */
		if(!disk){
			r=ENODEV;
			break;
		}
		bool match=false;
		r=driver->fs_probe(disk,&match);
		blk_disk_probe_put(disk);
		if(r==ENOMEM)break;
		if(r||!match){
			if(r==ESTALE||r==ENOMEDIUM)*again=r;
			r=0;
			continue;
		}
		file*root=NULL;
		r=efi_file_open_block(driver,record->id,true,&root);
		/* A read-only probe may be refused by a live writable shared volume. */
		if (r == EROFS)
			r = efi_file_open_block(driver, record->id, false, &root);
		if(!r){
			file_unref(root);
			*matched=driver;
			break;
		}
		/* A live writable volume is already a successful media probe. */
		if(r==EROFS){
			*matched=driver;
			r=0;
			break;
		}
		if(r==ENOMEM)break;
		if(r==EBUSY||r==EAGAIN||r==ESTALE||r==ENOMEDIUM)*again=r;
		r=0;
	}
	free(drivers);
	return r;
}

int efi_file_refresh_block(efi_domain*domain,efi_file_state*state,efi_provider_refresh_kind kind){
	uint64_t generation=blk_registry_generation();
	if(generation==state->disk_generation)return 0;
	size_t written=0,total=0;
	int r=efi_media_snapshot(domain,NULL,0,&written,&total);
	if(r)return r;
	blk_disk_record*records=total?calloc(total,sizeof(*records)):NULL;
	bool retry=false;
	if(total&&!records)return ENOMEM;
	r=efi_media_snapshot(domain,records,total,&written,&total);
	if(r||written!=total){
		free(records);
		return r?:EAGAIN;
	}
	bool background=efi_provider_discovery_current(domain);
	if(kind==EFI_PROVIDER_REFRESH_DISCOVER)domain->discovery_retry_disk[0]=0,domain->discovery_retry_error=0;
	for(size_t i=0;i<written;i++){
		if(!records[i].media_present||volume_for_disk(domain,state,&records[i]))continue;
		if(kind==EFI_PROVIDER_REFRESH_METADATA||!efi_media_id_permitted(domain,records[i].id,PERM_READ))continue;
		/* Reading every disk takes longer than a handoff waits for this thread. */
		if(background&&sched_handoff_pending()){
			r=EINTR;
			break;
		}
		fs_driver*driver=NULL;
		int again=0;
		r=probe_volume(&records[i],&driver,&again);
		if(again){
			retry=true;
			strlcpy(domain->discovery_retry_disk,records[i].name,sizeof(domain->discovery_retry_disk));
			domain->discovery_retry_error=again;
		}
		if(r==ENOMEM)break;
		if(r||!driver){
			if(r==ESTALE||r==ENOMEDIUM)retry=true;
			r=0;
			continue;
		}
		efi_file_volume*volume=zalloc(sizeof(*volume));
		if(!volume){
			r=ENOMEM;
			break;
		}
		volume->kind=EFI_FILE_VOLUME_BLOCK;
		volume->driver=driver;
		volume->disk_id=records[i].id;
		volume->media_generation=records[i].generation;
		if((r=efi_file_publish_volume(domain,state,volume))){
			free(volume);
			break;
		}
	}
	for(list*l=list_first(state->volumes);l;l=list_next(l)){
		container_val(volume,l,efi_file_volume,node);
		if(!volume->disk_id||!volume->present)continue;
		bool found=false;
		for(size_t i=0;i<written;i++)if(records[i].id==volume->disk_id&&records[i].media_present)found=true;
		if(volume->kind==EFI_FILE_VOLUME_BLOCK&&!efi_media_id_permitted(domain,volume->disk_id,PERM_READ))found=false;
		if(!found)efi_file_retire_volume(domain,volume);
	}
	if(!r&&!retry&&kind==EFI_PROVIDER_REFRESH_DISCOVER)state->disk_generation=generation;
	free(records);
	if(!r&&retry)r=EAGAIN;
	return r;
}
