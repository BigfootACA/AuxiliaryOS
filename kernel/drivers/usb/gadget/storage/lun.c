/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include"storage.h"

mutex storage_lock=mutex_initiator("usb-storage");
storage_lun storage_luns[STORAGE_LUNS];

int storage_lun_sync(storage_lun*lun){
	if(lun->ejected)return ENOMEDIUM;
	return lun->disk?blk_flush(lun->disk):file_sync(lun->backing);
}

static void storage_lun_close(storage_lun*lun){
	if(lun->disk){
		if(lun->range_claim)
			blk_release_range(lun->disk,lun,0,lun->disk->capacity);
		else blk_release(lun->disk,lun);
		blk_disk_put(lun->disk);
	}
	if(lun->backing)file_close(lun->backing);
	lun->disk=NULL;
	lun->backing=NULL;
	lun->ejected=true;
}

int storage_lun_load(storage_lun*lun){
	file*fo=lun->pending;
	gendisk*disk=NULL;
	size_t bytes=0;
	unsigned block=512;
	int r;
	if(!lun->ejected)return 0;
	lun->pending=NULL;
#ifdef CONFIG_SELFTEST
	if(!fo&&!lun->fd_backing){
		r=file_open(NULL,&fo,lun->path,(lun->read_only?FILE_READ:FILE_RW)|FILE_NOFOLLOW);
		if(r)return r;
	}
#endif
	if(!fo)return ENOMEDIUM;
	if(fo->type==FILE_BLOCK){
		if(!(disk=blk_disk_get_by_dev(fo->rdev))){r=ENODEV;goto fail;}
		r=blk_claim_range(disk,lun,0,disk->capacity);
		lun->range_claim=!r;
		if(r)goto fail;
		if(!blk_disk_media_present(disk))r=ENOMEDIUM;
		else if(!lun->read_only&&blk_disk_read_only(disk))r=EROFS;
		else if(disk->capacity>INT64_MAX/512U)r=EOVERFLOW;
		else{
			bytes=disk->capacity*512U;
			block=disk->logical_block_size?:512U;
		}
		if(r){
			blk_release_range(disk,lun,0,disk->capacity);
			goto fail;
		}
	}else if(fo->type!=FILE_NORMAL){r=EINVAL;goto fail;}
	else if((r=file_get_size(fo,&bytes)))goto fail;
	bool too_large=false;
#if WORD_SIZE==8
	too_large=bytes>INT64_MAX;
#endif
	if(!bytes||too_large||block<512U||block>STORAGE_BUFFER_MIN||
	   (block&(block-1U))||bytes%block){
		r=EINVAL;
		if(disk)blk_release_range(disk,lun,0,disk->capacity);
		goto fail;
	}
	lun->backing=fo;
	lun->disk=disk;
	lun->bytes=bytes;
	lun->block_size=block;
	lun->ejected=false;
	lun->sense=0x062800;
	lun->attention=true;
	return 0;
fail:
	if(disk)blk_disk_put(disk);
	file_close(fo);
	return r;
}

int storage_lun_eject(storage_lun*lun,unsigned pins){
	int r=0;
	if(!lun)return EINVAL;
	mutex_lock_uninterruptible(&storage_lock);
	if(!lun->used)r=ENOENT;
	else if(!lun->removable)r=EINVAL;
	else if(lun->prevent||lun->loading||lun->removing||lun->users!=pins)r=EBUSY;
	else if(!lun->ejected)lun->removing=true;
	mutex_unlock(&storage_lock);
	if(r||lun->ejected)return r;
	if(!(r=storage_lun_sync(lun)))storage_lun_close(lun);
	mutex_lock_uninterruptible(&storage_lock);
	lun->removing=false;
	mutex_unlock(&storage_lock);
	return r;
}

static int storage_lun_add_common(unsigned id,const char*path,file*backing,
	bool read_only,bool removable){
	storage_lun*lun;
	int r;
	if(id>=STORAGE_LUNS||(!backing&&(!path||path[0]!='/'||strlen(path)>=FILE_PATH_MAX))){
		if(backing)file_unref(backing);
		return EINVAL;
	}
	mutex_lock_uninterruptible(&storage_lock);
	lun=&storage_luns[id];
	if(lun->used||lun->loading||lun->removing){
		if(backing)file_unref(backing);
		r=EEXIST;
		goto out;
	}
	memzero(lun,sizeof(*lun));
	if(backing){
		strlcpy(lun->path,backing->name[0]?backing->name:"fd",
			sizeof(lun->path));
		lun->pending=backing;
		lun->fd_backing=true;
	}else strlcpy(lun->path,path,sizeof(lun->path));
	lun->read_only=read_only;
	lun->removable=removable;
	lun->ejected=true;
	lun->used=true;
	lun->loading=true;
	mutex_unlock(&storage_lock);
	r=storage_lun_load(lun);
	mutex_lock_uninterruptible(&storage_lock);
	lun->loading=false;
	if(r)memzero(lun,sizeof(*lun));
out:
	mutex_unlock(&storage_lock);
	return r;
}

#ifdef CONFIG_SELFTEST
int storage_lun_add(unsigned id,const char*path,bool read_only,bool removable){
	return storage_lun_add_common(id,path,NULL,read_only,removable);
}
#endif

int storage_lun_add_image(unsigned id,file*backing,bool read_only,
	bool removable){
	file_flag access=read_only?FILE_READ:FILE_RW;
	int r=0;
	if(!backing)return EINVAL;
	if(backing->type!=FILE_NORMAL)r=EINVAL;
	else if((backing->flags&access)!=access||(backing->flags&FILE_PATH)||
		(!read_only&&(backing->flags&FILE_APPEND)))r=EACCES;
	for(file*at=backing;!r&&at;at=at->parent)
		if(at->fs&&at->fs->drv&&!strcmp(at->fs->drv->name,"devtmpfs"))r=EINVAL;
	if(r){file_unref(backing);return r;}
	return storage_lun_add_common(id,NULL,backing,read_only,removable);
}

int storage_lun_remove(unsigned id){
	storage_lun*lun;
	int r=0;
	if(id>=STORAGE_LUNS)return EINVAL;
	mutex_lock_uninterruptible(&storage_lock);
	lun=&storage_luns[id];
	if(!lun->used)r=ENOENT;
	else if(lun->users||lun->loading||lun->removing||(!lun->ejected&&lun->prevent))r=EBUSY;
	else if(!lun->ejected)lun->removing=true;
	else memzero(lun,sizeof(*lun));
	mutex_unlock(&storage_lock);
	if(!r&&lun->removing){
		if(!(r=storage_lun_sync(lun)))storage_lun_close(lun);
		mutex_lock_uninterruptible(&storage_lock);
		lun->removing=false;
		if(!r)memzero(lun,sizeof(*lun));
		mutex_unlock(&storage_lock);
	}
	return r;
}

unsigned storage_max_lun(void){
	unsigned maximum=0;
	mutex_lock_uninterruptible(&storage_lock);
	for(unsigned i=0;i<STORAGE_LUNS;i++)if(storage_luns[i].used)maximum=i;
	mutex_unlock(&storage_lock);
	return maximum;
}
