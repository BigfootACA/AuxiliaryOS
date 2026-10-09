/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"filesystem-private.h"

static void release_disk(void*disk){
	blk_disk_put(disk);
}

int efi_file_open_fat(uint64_t disk_id,bool probe,file**output){
	gendisk*disk=blk_disk_get_by_id(disk_id);
	if(!disk)return ENODEV;
	fs_driver*driver=fs_driver_lookup("fat");
	if(!driver||!driver->fs_mount){
		blk_disk_put(disk);
		return ENOTSUP;
	}
	filesystem*fs=filesystem_new();
	if(!fs){
		blk_disk_put(disk);
		return ENOMEM;
	}
	fs->anonymous=true;
	fs->drv=driver;
	fs->source=disk;
	fs->source_release=release_disk;
	fs->dev=disk->dev;
	fs->mount_flags=probe||blk_disk_read_only(disk)?MS_RDONLY:0;
	strlcpy(fs->name,disk->name,sizeof(fs->name));
	strlcpy(fs->source_name,disk->name,sizeof(fs->source_name));
	file*root=file_new();
	if(!root){
		filesystem_unref(fs);
		return ENOMEM;
	}
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER;
	root->flags=FILE_RW;
	int r=driver->fs_mount(fs,root);
	filesystem_unref(fs);
	if(r){
		file_unref(root);
		return r;
	}
	*output=root;
	return 0;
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

static int possible_fat(const blk_disk_record*record,bool*possible){
	*possible=false;
	gendisk*disk=blk_disk_get_by_id(record->id);
	if(!disk)return ENODEV;
	void*buffer=memalign(MAX(record->io_align,sizeof(uintn_t)),record->logical_block_size);
	if(!buffer){
		blk_disk_put(disk);
		return ENOMEM;
	}
	int r=blk_read(disk,0,buffer,record->logical_block_size);
	if(!r&&record->logical_block_size>=512){
		/* A read-only hint avoids trying a filesystem claim on ordinary raw media. */
		const uint8_t*boot=buffer;
		uint16_t sector=boot[11]|(uint16_t)boot[12]<<8;
		uint16_t reserved=boot[14]|(uint16_t)boot[15]<<8;
		unsigned cluster=boot[13];
		*possible=boot[510]==0x55&&boot[511]==0xAA&&sector>=512&&sector<=4096&&!(sector&(sector-1))&&
			cluster&&!(cluster&(cluster-1))&&reserved&&boot[16];
	}
	free(buffer);
	blk_disk_put(disk);
	return r;
}

int efi_file_refresh_fat(efi_domain*domain,efi_file_state*state,efi_provider_refresh_kind kind){
	uint64_t generation=blk_registry_generation();
	if(generation==state->disk_generation)return 0;
	size_t written=0,total=0;
	int r=blk_registry_snapshot(NULL,0,&written,&total);
	if(r)return r;
	blk_disk_record*records=total?calloc(total,sizeof(*records)):NULL;
	bool retry=false;
	if(total&&!records)return ENOMEM;
	if((r=blk_registry_snapshot(records,total,&written,&total))||written<total){
		free(records);
		return r?:EAGAIN;
	}
	for(size_t i=0;i<written;i++){
		if(!records[i].media_present||volume_for_disk(domain,state,&records[i]))continue;
		if(kind==EFI_PROVIDER_REFRESH_METADATA)continue;
		bool possible=false;
		r=possible_fat(&records[i],&possible);
		if(r==ENOMEM)break;
		if(r||!possible){
			if(r==ENODEV||r==ESTALE||r==ENOMEDIUM)retry=true;
			r=0;
			continue;
		}
		file*root=NULL;
		r=efi_file_open_fat(records[i].id,true,&root);
		if(r==ENOMEM)break;
		if(r){
			if(r==EBUSY||r==EAGAIN||r==ESTALE||r==ENOMEDIUM)retry=true;
			r=0;
			continue;
		}
		file_unref(root);
		efi_file_volume*volume=zalloc(sizeof(*volume));
		if(!volume){
			r=ENOMEM;
			break;
		}
		volume->kind=EFI_FILE_VOLUME_FAT;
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
		if(!found)efi_file_retire_volume(domain,volume);
	}
	if(!r&&!retry&&kind==EFI_PROVIDER_REFRESH_DISCOVER)state->disk_generation=generation;
	free(records);
	return r;
}
