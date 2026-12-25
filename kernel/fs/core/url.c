/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Direct filesystem URL access without a mount-table entry
 *
 * The first access to scheme://[device]/ mounts that device anonymously; every
 * later path, stat and readdir reuses it instead of mounting again. A volume
 * stays until it is explicitly unmounted (umount on the URL) or removed. Any
 * user can name a file as a source, so those mounts are a bounded cache: the
 * unused ones beyond it go when another is added, and all of them when memory
 * runs short.
 */

#include"fs.h"
#include<kernel/core/board-serial.h>
#include<kernel/core/initdata.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/fs/block-volume.h>
#include<kernel/mm/page.h>
#include<kernel/task/workqueue.h>

#define FILE_URL_IDLE_MAX 16U
#define FILE_URL_IDLE_BYTES (32U<<20)

typedef struct file_url_entry file_url_entry;

struct file_url_entry{
	file_url_entry*next;
	fs_driver*driver;
	/* The disk identity; the reference itself is owned by the filesystem. */
	gendisk*disk;
	/* Keep the resolved source alive so its filesystem/inode identity is stable. */
	file*backing;
	filesystem*fs;
	file*root;
};

static spinlock file_url_lock=spinlock_initiator;
/* The most recently used first. */
static file_url_entry*file_url_entries;
/* Taken off by memory reclaim, to be released where it may sleep. */
static file_url_entry*file_url_dead;
static work_struct file_url_release_work;

static bool file_url_scheme_char(char value){
	return
		(value>='a'&&value<='z')||(value>='A'&&value<='Z')||
		(value>='0'&&value<='9')||value=='-'||value=='_'||value=='+'||value=='.';
}

static int file_url_hex(char value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

/* Find the closing bracket without treating escaped brackets as nesting. */
static int file_url_bracket(const char*description,size_t*length){
	unsigned depth=1;
	if(unlikely(!description||!length))RET(EINVAL);
	for(size_t at=0;description[at];at++){
		if(description[at]=='['){
			if(unlikely(++depth>FILE_URL_NEST_MAX))RET(ELOOP);
		}else if(description[at]==']'){
			if(--depth==0){
				*length=at;
				return 0;
			}
		}else if(description[at]=='%'){
			int high,low;
			unsigned value;
			if(unlikely(!description[at+1]||!description[at+2]))RET(EINVAL);
			if(unlikely((high=file_url_hex(description[at+1]))<0))RET(EINVAL);
			if(unlikely((low=file_url_hex(description[at+2]))<0))RET(EINVAL);
			value=(unsigned)(high<<4|low);
			if(unlikely(value!='['&&value!=']'&&value!='%'))RET(EINVAL);
			at+=2;
		}
	}
	RET(EINVAL);
}

static char*file_url_decode(
	const char*description,size_t length,size_t*decoded_length
){
	char*decoded;
	size_t to=0;
	unsigned depth=1;
	if(unlikely(!(decoded=malloc(length+1U))))return NULL;
	for(size_t from=0;from<length;from++){
		if(description[from]=='[')depth++;
		else if(description[from]==']')depth--;
		if(description[from]=='%'&&depth==1U){
			decoded[to++]=(char)(file_url_hex(description[from+1])<<4|
				file_url_hex(description[from+2]));
			from+=2;
		}else decoded[to++]=description[from];
	}
	decoded[to]=0;
	if(decoded_length)*decoded_length=to;
	return decoded;
}

int file_url_get_source(const char*url,char**source){
	const char*scheme_end,*device;
	size_t length;
	int r;

	if(unlikely(!url||!source))RET(EINVAL);
	*source=NULL;
	if(unlikely(!file_path_is_url(url)||(scheme_end=strstr(url,"://"))==NULL))RET(EINVAL);
	device=scheme_end+3U;
	if(unlikely(device[0]!='['))RET(EINVAL);
	if(unlikely((r=file_url_bracket(device+1U,&length))!=0))return r;
	if(unlikely(!length||(device[length+2U]&&device[length+2U]!='/')))RET(EINVAL);
	if(unlikely(!(*source=file_url_decode(device+1U,length,NULL))))RET(ENOMEM);
	return 0;
}

bool file_path_is_url(const char*path){
	const char*separator;
	if(unlikely(!path||!path[0]))return false;
	if(!((path[0]>='a'&&path[0]<='z')||(path[0]>='A'&&path[0]<='Z')))return false;
	if(unlikely(!(separator=strstr(path,"://"))||separator==path))return false;
	for(const char*cursor=path;cursor<separator;cursor++)
		if(!file_url_scheme_char(*cursor))return false;
	return true;
}

static int file_url_block_device(
	gendisk**out,const char*description,size_t length
){
	gendisk*disk=NULL;
	const char*selector,*value,*separator;
	size_t selector_length,value_length;
	char name[FILE_NAME_MAX];
	if(unlikely(!out||!description))RET(EINVAL);
	*out=NULL;
	if(unlikely(length<=6U||strncmp(description,"block:",6U)))RET(ENOTSUP);
	selector=description+6U;
	if(unlikely(!(separator=memchr(selector,':',length-6U))))RET(EINVAL);
	selector_length=(size_t)(separator-selector);
	value=separator+1U;
	value_length=length-6U-selector_length-1U;
	if(unlikely(!selector_length||!value_length||value_length>=sizeof(name)))RET(EINVAL);
	if(unlikely(memchr(value,'/',value_length)))RET(EINVAL);
	memcpy(name,value,value_length);
	name[value_length]=0;
	if(selector_length==6U&&!memcmp(selector,"kernel",6U))disk=blk_disk_get_by_name(name);
	else if(selector_length==9U&&!memcmp(selector,"partlabel",9U))disk=blk_disk_get_by_partlabel(name);
	else RET(ENOTSUP);
	/* ENXIO, not ENOENT: the device is missing (perhaps not probed yet), not a file on it. */
	if(unlikely(!disk))RET(ENXIO);
	*out=disk;
	return 0;
}

static int file_url_mount_block(
	filesystem**out,file**root_out,fs_driver*driver,gendisk*disk
){
	file*root=NULL;
	if(unlikely(!out||!root_out||!driver||!disk))RET(EINVAL);
	*out=NULL,*root_out=NULL;
	int r=file_open_block_volume(driver,disk->registry_id,true,&root);
	blk_disk_put(disk);
	if(r)return r;
	*out=filesystem_ref(root->fs),*root_out=root;
	return 0;
}

/* The cached root for driver on disk, with a reference for the caller. file_url_lock is held. */
static file*file_url_find_locked(fs_driver*driver,gendisk*disk,file*backing){
	for(file_url_entry**at=&file_url_entries,*entry;(entry=*at);at=&entry->next)
		if((entry->driver==driver||(disk&&entry->driver->fs_mount==driver->fs_mount&&
			entry->driver->fs_umount==driver->fs_umount))&&(disk?entry->disk==disk:
			entry->backing&&file_same_inode(entry->backing,backing))){
			*at=entry->next;
			entry->next=file_url_entries,file_url_entries=entry;
			return file_ref(entry->root);
		}
	return NULL;
}

/* Only a file-backed mount that no file, directory or mount uses; the entry and its root hold it. */
static bool file_url_idle(const file_url_entry*entry){
	return entry->backing&&file_ref_count(entry->root)==1&&filesystem_unused(entry->fs,2);
}

/* Take off the idle entries beyond count and bytes, keeping the latest used. file_url_lock is held. */
static file_url_entry*file_url_trim_locked(unsigned count,size_t bytes){
	file_url_entry*dead=NULL,**at=&file_url_entries,*entry;
	unsigned kept=0;
	size_t held=0;
	while((entry=*at)){
		if(file_url_idle(entry)){
			if(kept<count&&entry->fs->idle_bytes<=bytes-held){
				kept++;
				held+=entry->fs->idle_bytes;
			}else{
				*at=entry->next;
				entry->next=dead,dead=entry;
				continue;
			}
		}
		at=&entry->next;
	}
	return dead;
}

/* Drop detached entries. Files still open keep their filesystem until they close. */
static void file_url_release(file_url_entry*entry){
	while(entry){
		file_url_entry*next=entry->next;
		file_unref(entry->root);
		filesystem_unref(entry->fs);
		if(entry->backing)file_unref(entry->backing);
		free(entry);
		entry=next;
	}
}

/* Drop every unused mount at once; whether there was any. */
static bool file_url_evict_idle(void){
	spinlock_lock(&file_url_lock);
	file_url_entry*dead=file_url_trim_locked(0,0);
	spinlock_unlock(&file_url_lock);
	file_url_release(dead);
	return dead;
}

#ifdef CONFIG_SELFTEST
unsigned file_url_cached_sources(void){
	unsigned count=0;
	spinlock_lock(&file_url_lock);
	for(file_url_entry*entry=file_url_entries;entry;entry=entry->next)
		if(entry->backing)count++;
	spinlock_unlock(&file_url_lock);
	return count;
}
#endif

static void file_url_release_dead(work_struct*work){
	(void)work;
	spinlock_lock(&file_url_lock);
	file_url_entry*dead=file_url_dead;
	file_url_dead=NULL;
	spinlock_unlock(&file_url_lock);
	file_url_release(dead);
}

static size_t file_url_shrink_count(void*private){
	size_t pages=0;
	(void)private;
	spinlock_lock(&file_url_lock);
	for(file_url_entry*entry=file_url_entries;entry;entry=entry->next)
		if(file_url_idle(entry))pages+=entry->fs->idle_bytes/PAGE_SIZE+1U;
	spinlock_unlock(&file_url_lock);
	return pages;
}

/* Releasing takes filesystem locks an allocating task may hold, so work does it. */
static size_t file_url_shrink_scan(void*private,size_t target){
	size_t pages=0;
	(void)private,(void)target;
	spinlock_lock(&file_url_lock);
	file_url_entry*dead=file_url_trim_locked(0,0),*last=NULL;
	for(file_url_entry*entry=dead;entry;entry=entry->next){
		pages+=entry->fs->idle_bytes/PAGE_SIZE+1U;
		last=entry;
	}
	if(last){
		last->next=file_url_dead;
		file_url_dead=dead;
	}
	spinlock_unlock(&file_url_lock);
	if(dead)(void)queue_work(system_wq,&file_url_release_work);
	return pages;
}

static mm_shrinker file_url_shrinker={
	.name="url-mounts",
	.count=file_url_shrink_count,
	.scan=file_url_shrink_scan,
};

static void file_url_cache_init(void){
	INIT_WORK(&file_url_release_work,file_url_release_dead);
	int r=mm_shrinker_register(&file_url_shrinker);
	if(r)log_warn("register URL mount shrinker failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(file_url_cache_init);

/*
 * Mount once and keep it: the entry holds the filesystem and its root. Two
 * first accesses racing each other keep whichever mount was recorded first.
 */
static int file_url_get_root(
	file**out,fs_driver*driver,gendisk*disk
){
	file_url_entry*entry;
	filesystem*fs=NULL;
	file*root=NULL;
	int r;
	spinlock_lock(&file_url_lock);
	*out=file_url_find_locked(driver,disk,NULL);
	spinlock_unlock(&file_url_lock);
	if(*out){
		blk_disk_put(disk);
		return 0;
	}
	if(unlikely(!(entry=zalloc(sizeof(*entry))))){
		blk_disk_put(disk);
		RET(ENOMEM);
	}
	/* The filesystem takes over the disk reference, also when mounting fails. */
	if(unlikely((r=file_url_mount_block(&fs,&root,driver,disk))!=0)){
		free(entry);
		return r;
	}
	entry->driver=driver,entry->disk=disk,entry->fs=fs,entry->root=root;
	spinlock_lock(&file_url_lock);
	if((*out=file_url_find_locked(driver,disk,NULL))){
		spinlock_unlock(&file_url_lock);
		file_unref(root);
		filesystem_unref(fs);
		free(entry);
		return 0;
	}
	entry->next=file_url_entries;
	file_url_entries=entry;
	*out=file_ref(root);
	spinlock_unlock(&file_url_lock);
	log_debug("mounted %s volume %s on first URL access",driver->name,fs->source_name);
	return 0;
}

/* Mount a driver-specific URL source after parsing, outside the cache lock. */
static int file_url_get_driver_root(
	file**out,fs_driver*driver,const char*key,size_t length
){
	file_url_entry*entry;
	filesystem*fs=NULL;
	file*root=NULL,*backing=NULL;
	int r;
	if(unlikely(!length))RET(EINVAL);
	if(unlikely(length>=FILE_PATH_MAX))RET(ENAMETOOLONG);
	if(unlikely(key[0]!='/'&&!file_path_is_url(key)))RET(EINVAL);
	/* Resolve in the caller's root/mount namespace and check DAC on every hit. */
	if((r=file_open_mode(NULL,&backing,key,
		FILE_READ|(file_path_is_url(key)?FILE_URL:0),0))!=0)return r;
	spinlock_lock(&file_url_lock);
	*out=file_url_find_locked(driver,NULL,backing);
	spinlock_unlock(&file_url_lock);
	if(*out){
		file_unref(backing);
		return 0;
	}
	if(unlikely(!(entry=zalloc(sizeof(*entry))))){
		file_unref(backing);
		RET(ENOMEM);
	}
	if(unlikely(!(fs=filesystem_new()))){
		file_unref(backing);
		free(entry);
		RET(ENOMEM);
	}
	fs->anonymous=true;
	fs->drv=driver;
	fs->mount_flags=MS_RDONLY|MS_NOSUID|MS_NODEV;
	fs->fixed_flags=MS_RDONLY;
	strlcpy(fs->name,driver->name,sizeof(fs->name));
	if(unlikely(!(root=file_new()))){
		file_unref(backing);
		free(entry);
		filesystem_unref(fs);
		RET(ENOMEM);
	}
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER;
	root->flags=FILE_READ;
	/* Mount exactly the file checked above, without a second path lookup. */
	r=driver->fs_url_mount(fs,root,backing,key,length);
	if(unlikely(r!=0)){
		file_unref(root);
		filesystem_unref(fs);
		file_unref(backing);
		free(entry);
		return r;
	}
	entry->driver=driver,entry->backing=backing,entry->fs=fs,entry->root=root;
	spinlock_lock(&file_url_lock);
	if((*out=file_url_find_locked(driver,NULL,backing))){
		spinlock_unlock(&file_url_lock);
		file_unref(root);
		filesystem_unref(fs);
		file_unref(backing);
		free(entry);
		return 0;
	}
	entry->next=file_url_entries;
	file_url_entries=entry;
	*out=file_ref(root);
	file_url_entry*dead=file_url_trim_locked(FILE_URL_IDLE_MAX,FILE_URL_IDLE_BYTES);
	spinlock_unlock(&file_url_lock);
	file_url_release(dead);
	log_debug("mounted %s URL source on first access",driver->name);
	return 0;
}

/* A disk being removed takes its URL mounts with it; open files still keep theirs. */
void file_url_forget_disk(gendisk*disk){
	file_url_entry*entry;
	for(;;){
		file_url_entry**at;
		spinlock_lock(&file_url_lock);
		for(at=&file_url_entries;*at;at=&(*at)->next)if((*at)->disk==disk)break;
		if(!(entry=*at)){
			spinlock_unlock(&file_url_lock);
			return;
		}
		*at=entry->next;
		spinlock_unlock(&file_url_lock);
		file_unref(entry->root);
		filesystem_unref(entry->fs);
		file_unref(entry->backing);
		free(entry);
	}
}

int file_url_umount(filesystem*fs){
	file_url_entry**at,*entry;
	if(unlikely(!fs))RET(EINVAL);
	if(fs->drv&&fs->drv->fs_sync){
		int r=fs->drv->fs_sync(fs);
		if(r)return r;
	}
	spinlock_lock(&file_url_lock);
	for(at=&file_url_entries;*at;at=&(*at)->next)if((*at)->fs==fs)break;
	if(!(entry=*at)){
		spinlock_unlock(&file_url_lock);
		RET(EINVAL);
	}
	*at=entry->next;
	spinlock_unlock(&file_url_lock);
	/* Open files keep the filesystem alive; it goes away with the last of them. */
	file_unref(entry->root);
	filesystem_unref(entry->fs);
	file_unref(entry->backing);
	free(entry);
	return 0;
}

#define FILE_URL_PARTLABEL "block:partlabel:"

static int file_url_finish(file**out,file_flag flag,int error){
	if(error||!*out)return error;
	(*out)->url_view=true;
	if(((*out)->type==FILE_CHAR||(*out)->type==FILE_BLOCK)&&
		!has_bit(flag,FILE_PATH)){
		file_unref(*out),*out=NULL;
		return EACCES;
	}
	return 0;
}

/*
 * An A/B partition named without its slot ("block:partlabel:modem" when only
 * modem_a and modem_b exist) means the boot slot's copy, androidboot.slot_suffix
 * or "_a" without one. A file the boot slot's copy lacks, or a copy that does
 * not mount, is looked for in the other slot's. The first failure is reported.
 */
static int file_url_open_slotted(
	file**out,fs_driver*driver,const char*device,size_t device_length,
	const char*path,file_flag flag,mode_t mode
){
	char active[FILE_NAME_MAX],alternate[FILE_NAME_MAX];
	const char*slots[2]={active,alternate};
	size_t prefix_length=sizeof(FILE_URL_PARTLABEL)-1U;
	int first=ENXIO,r;
	bool tried=false;
	if(device_length<=prefix_length||memcmp(device,FILE_URL_PARTLABEL,prefix_length))return EINVAL;
	if((r=blk_partlabel_slot_candidates(
		device+prefix_length,active,sizeof(active),alternate,sizeof(alternate)))!=0)return r;
	for(unsigned index=0;index<2U;index++){
		char label[FILE_PATH_MAX];
		gendisk*disk;
		file*root=NULL;
		int written=snprintf(label,sizeof(label),"%s%s",FILE_URL_PARTLABEL,slots[index]);
		if(written<0||(size_t)written>=sizeof(label))RET(ENAMETOOLONG);
		if((r=file_url_block_device(&disk,label,(size_t)written))!=0)continue;
		if((r=file_url_get_root(&root,driver,disk))==0){
			root->url_view=true;
			r=file_open_mode(root,out,path[0]?path:".",flag,mode);
			file_unref(root);
			r=file_url_finish(out,flag,r);
			if(!r)return 0;
		}
		if(!tried)first=r;
		tried=true;
	}
	return first;
}

int file_url_open_mode(
	file**out,const char*url,file_flag flag,mode_t mode
){
	const char*scheme_end,*device,*source_end,*path;
	size_t scheme_length,device_length=0,decoded_length;
	char*description=NULL;
	char scheme[FILE_NAME_MAX];
	fs_driver*driver;
	gendisk*disk;
	file*root=NULL;
	int r;
	if(unlikely(!out||!url))RET(EINVAL);
	*out=NULL;
	if(unlikely(has_bit(flag,FILE_WRITE)||has_bit(flag,FILE_CREATE)))RET(EROFS);
	if(unlikely(!file_path_is_url(url)||(scheme_end=strstr(url,"://"))==NULL))RET(EINVAL);
	scheme_length=(size_t)(scheme_end-url);
	if(unlikely(scheme_length>=sizeof(scheme)))RET(ENAMETOOLONG);
	memcpy(scheme,url,scheme_length);
	scheme[scheme_length]=0;
	device=scheme_end+3U;
	if(unlikely(device[0]!='['))RET(EINVAL);
	device++;
	if(unlikely((r=file_url_bracket(device,&device_length))!=0))return r;
	source_end=device+device_length;
	if(unlikely(source_end[1]!='/'))RET(EINVAL);
	if(unlikely(!device_length))RET(EINVAL);
	path=source_end+1U;
	if(unlikely(!(driver=fs_driver_lookup(scheme))))RET(ENODEV);
	if(unlikely(!driver->fs_url_mount&&(!driver->requires_device||!driver->fs_mount)))RET(ENOTSUP);
	/* Joined paths such as "vfat://[d]//image" stay inside the volume. */
	while(*path=='/')path++;
	if(unlikely(!(description=file_url_decode(device,device_length,&decoded_length))))RET(ENOMEM);
	device=description,device_length=decoded_length;
	if(driver->fs_url_mount){
		r=file_url_get_driver_root(&root,driver,description,device_length);
		/* Unused mounts charged to the caller's group must not keep it from mounting. */
		if(r==ENOMEM&&file_url_evict_idle())
			r=file_url_get_driver_root(&root,driver,description,device_length);
		if(likely(r==0)){
			root->url_view=true;
			r=file_open_mode(root,out,path[0]?path:".",flag,mode);
		}
		r=file_url_finish(out,flag,r);
		free(description);
		if(root)file_unref(root);
		return r;
	}
	r=file_url_block_device(&disk,device,device_length);
	if(r==ENXIO&&device_length>=sizeof(FILE_URL_PARTLABEL)-1U&&
		!memcmp(device,FILE_URL_PARTLABEL,sizeof(FILE_URL_PARTLABEL)-1U)){
		r=file_url_open_slotted(out,driver,device,device_length,path,flag,mode);
		goto done;
	}
	if(unlikely(r!=0))goto done;
	if(unlikely((r=file_url_get_root(&root,driver,disk))!=0))goto done;
	root->url_view=true;
	r=file_open_mode(root,out,path[0]?path:".",flag,mode);
	r=file_url_finish(out,flag,r);
done:
	if(root)file_unref(root);
	free(description);
	return r;
}
