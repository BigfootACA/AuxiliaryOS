/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* File-backed block devices, attached through the loop core. */

#define TAG "loop"
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/fs/sysfs.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/task/fd.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/shmem.h>
#include<kernel/ns/capable.h>
#include<linux/loop.h>
#include<stdio.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include"block-partition-private.h"
#include"block-test-hook.h"
#include"loop-private.h"

#define LOOP_MIN_BLOCK 512U
/* ISO images use CD sectors so El Torito and UDF see their geometry. */
#define LOOP_ISO_BLOCK 2048U
#define LOOP_MAX_BLOCK 4096U
#define LOOP_PRIVATE_COPY_MAX (256U*1024U*1024U)
#define LOOP_COPY_CHUNK (64U*1024U)

typedef enum loop_state{
	LOOP_STATE_UNBOUND,
	LOOP_STATE_CONFIGURING,
	LOOP_STATE_BOUND,
	LOOP_STATE_RUNDOWN,
	LOOP_STATE_REMOVING,
}loop_state;

typedef struct loop_device{
	gendisk disk;
	request_queue queue;
	file*backing;
	uint64_t offset;
	uint64_t bytes;
	uint64_t size_limit;
	unsigned block;
	unsigned file_users;
	loop_state state;
	bool detach_active;
	bool autoclear;
	bool autoclear_pending;
	bool opened_once;
	bool partscan;
	bool direct_io;
	bool private_copy;
	size_t private_bytes;
	uint8_t*private_data;
	file_read_guard*private_guard;
	bool registered;
	bool rescan_blocked;
	bool sysfs_registered;
	char file_name[LO_NAME_SIZE];
	struct sysfs_attribute sysfs[6];
	char sysfs_path[6][FILE_PATH_MAX];
	struct{struct loop_device*loop;unsigned index;} sysfs_context[6];
}loop_device;

typedef struct loop_config_state{
	file*backing;
	uint8_t*private_data;
	size_t private_bytes;
	file_read_guard*private_guard;
	uint64_t bytes;
	unsigned block;
	bool direct_io;
}loop_config_state;

static mutex loop_lock=mutex_initiator("loop");

static loop_state loop_state_read(loop_device*loop){
	return loop?__atomic_load_n(&loop->state,__ATOMIC_ACQUIRE):LOOP_STATE_UNBOUND;
}

static void loop_state_write(loop_device*loop,loop_state state){
	__atomic_store_n(&loop->state,state,__ATOMIC_RELEASE);
}

static bool loop_flag_read(bool*flag){
	return __atomic_load_n(flag,__ATOMIC_ACQUIRE);
}

static void loop_flag_write(bool*flag,bool value){
	__atomic_store_n(flag,value,__ATOMIC_RELEASE);
}

static int loop_sysfs_value(void*context,uint64_t offset,void*buffer,size_t size,size_t*done);
static int loop_sysfs_size(void*context,size_t*size);
static bool loop_block_valid(unsigned block);

static const char*const loop_sysfs_names[]={
	"backing_file","offset","sizelimit","autoclear","partscan","dio"
};
#ifdef CONFIG_FULL_SELFTEST
static blk_test_hook sysfs_read_test_hook;
#endif

static int loop_sysfs_format(loop_device*loop,unsigned index,char*out,size_t size){
	char value[FILE_PATH_MAX];
	uint64_t number=0;
	bool flag=false;
	if(!loop||index>=ARRAY_SIZE(loop_sysfs_names)||!out)return EINVAL;
#ifdef CONFIG_FULL_SELFTEST
	blk_test_hook_call(&sysfs_read_test_hook,&loop->disk);
#endif
	if(loop_state_read(loop)!=LOOP_STATE_BOUND||mutex_trylock(&loop_lock))return ENXIO;
	if(loop->state!=LOOP_STATE_BOUND){
		mutex_unlock(&loop_lock);
		return ENXIO;
	}
	switch(index){
	case 0:
		if(loop->backing&&file_get_path(loop->backing,value,sizeof(value)))
			break;
		value[0]=0;
		break;
	case 1:number=loop->offset;snprintf(value,sizeof(value),"%llu",(unsigned long long)number);break;
	case 2:number=loop->size_limit;snprintf(value,sizeof(value),"%llu",(unsigned long long)number);break;
	case 3:flag=loop_flag_read(&loop->autoclear);snprintf(value,sizeof(value),"%u",flag);break;
	case 4:flag=loop->partscan;snprintf(value,sizeof(value),"%u",flag);break;
	default:flag=loop->direct_io;snprintf(value,sizeof(value),"%u",flag);break;
	}
	mutex_unlock(&loop_lock);
	return snprintf(out,size,"%s\n",value)>=0?0:EOVERFLOW;
}

static int loop_sysfs_size(void*context,size_t*size){
	char value[FILE_PATH_MAX];
	int r;
	if(!context||!size)return EINVAL;
	struct{struct loop_device*loop;unsigned index;}*ctx=context;
	if((r=loop_sysfs_format(ctx->loop,ctx->index,value,sizeof(value))))return r;
	*size=strlen(value);return 0;
}

static int loop_sysfs_value(void*context,uint64_t offset,void*buffer,size_t size,size_t*done){
	char value[FILE_PATH_MAX];
	struct{struct loop_device*loop;unsigned index;}*ctx=context;
	loop_device*loop=ctx->loop;
	unsigned index=ctx->index;
	int r;
	if(!buffer||!done)return EINVAL;
	if((r=loop_sysfs_format(loop,index,value,sizeof(value))))return r;
	*done=offset<strlen(value)?MIN(size,strlen(value)-(size_t)offset):0;
	if(*done)memcpy(buffer,value+offset,*done);
	return 0;
}

static int loop_sysfs_register(loop_device*loop){
	unsigned i=0;
	int r;
	for(;i<ARRAY_SIZE(loop_sysfs_names);i++){
		snprintf(loop->sysfs_path[i],sizeof(loop->sysfs_path[i]),
			"/block/%s/loop/%s",loop->disk.name,loop_sysfs_names[i]);
		loop->sysfs_context[i]=(typeof(loop->sysfs_context[i])){
			.loop=loop,.index=i};
		loop->sysfs[i]=(sysfs_attribute){
			.path=loop->sysfs_path[i],.mode=0444,
			.context=&loop->sysfs_context[i],.read=loop_sysfs_value,
			.get_size=loop_sysfs_size};
		if((r=sysfs_register_attribute(&loop->sysfs[i])))goto fail;
	}
	return 0;
fail:
	while(i--)sysfs_unregister_attribute(&loop->sysfs[i]);
	memzero(loop->sysfs,sizeof(loop->sysfs));
	return r;
}

static void loop_sysfs_unregister(loop_device*loop){
	if(!loop)return;
	for(unsigned i=0;i<ARRAY_SIZE(loop_sysfs_names);i++)
		if(loop->sysfs[i].path)sysfs_unregister_attribute(&loop->sysfs[i]);
	memzero(loop->sysfs,sizeof(loop->sysfs));
}

static loop_device loops[LOOP_LIMIT];
static spinlock loop_private_memory_lock=spinlock_initiator;
static size_t loop_private_memory;
static const block_device_operations loop_ops;
static void loop_autoclear_workfn(work_struct*work);
static DECLARE_DELAYED_WORK(loop_autoclear_work,loop_autoclear_workfn);
#ifdef CONFIG_FULL_SELFTEST
static blk_test_hook detach_test_hook;
static blk_test_hook open_test_hook;
static blk_test_hook remove_test_hook;

void loop_set_detach_test_hook(loop_detach_test_hook hook,void*private){
	blk_test_hook_set(&detach_test_hook,hook,private);
}

void loop_set_open_test_hook(loop_open_test_hook hook,void*private){
	blk_test_hook_set(&open_test_hook,hook,private);
}

void loop_set_remove_test_hook(loop_open_test_hook hook,void*private){
	blk_test_hook_set(&remove_test_hook,hook,private);
}

void loop_set_sysfs_read_test_hook(void(*hook)(gendisk*disk,void*private),
	void*private){
	blk_test_hook_set(&sysfs_read_test_hook,hook,private);
}
#endif

/* Pin the file while inspecting the backing filesystem outside loop_lock. */
bool blk_readonly_ram_loop(gendisk*disk){
	file*backing=NULL;
	struct statfs stats={0};
	if(!disk)return false;
	mutex_lock_uninterruptible(&loop_lock);
	for(unsigned i=0;i<LOOP_LIMIT;i++){
		loop_device*loop=loops+i;
		if(&loop->disk!=disk)continue;
		if(loop_state_read(loop)==LOOP_STATE_BOUND&&loop->disk.read_only&&
		   loop->backing&&loop->backing->type==FILE_NORMAL)
			backing=file_ref(loop->backing);
		break;
	}
	mutex_unlock(&loop_lock);
	if(!backing)return false;
	bool ok=!file_statfs(backing,&stats)&&stats.f_type==0x01021994;
	file_unref(backing);
	return ok;
}

/* The backing file, or block node, is on a device which is gone. */
static bool loop_lower_gone(gendisk*disk){
	loop_device*loop=disk?disk->private:NULL;
	file*backing=NULL;
	gendisk*lower;
	bool gone=false;
	if(!loop)return false;
	mutex_lock_uninterruptible(&loop_lock);
	if(loop_state_read(loop)==LOOP_STATE_BOUND&&!loop->private_copy&&loop->backing)
		backing=file_ref(loop->backing);
	mutex_unlock(&loop_lock);
	if(!backing)return false;
	if(backing->type==FILE_BLOCK){
		if((lower=blk_disk_get_by_dev(backing->rdev))){
			gone=blk_disk_is_gone(lower);
			blk_disk_put(lower);
		}else gone=blk_dev_is_removed(backing->rdev);
	}else gone=filesystem_gone(backing->fs);
	file_unref(backing);
	return gone;
}

static gendisk*loop_lower(gendisk*disk,unsigned index){
	loop_device*loop=disk?disk->private:NULL;
	file*backing=NULL;
	gendisk*lower;
	if(!loop||index)return NULL;
	mutex_lock_uninterruptible(&loop_lock);
	if(loop_state_read(loop)==LOOP_STATE_BOUND&&!loop->private_copy&&loop->backing)
		backing=file_ref(loop->backing);
	mutex_unlock(&loop_lock);
	if(!backing)return NULL;
	lower=blk_disk_get_by_file(backing);
	file_unref(backing);
	return lower;
}

static loop_device*loop_find_locked(const char*name){
	if(!name)return NULL;
	for(unsigned i=0;i<LOOP_LIMIT;i++)
		if((loop_state_read(loops+i)==LOOP_STATE_BOUND||
			loop_state_read(loops+i)==LOOP_STATE_RUNDOWN)&&
			!strcmp(loops[i].disk.name,name))return loops+i;
	return NULL;
}

static int loop_register_locked(loop_device*loop){
	int r;
	if(!loop)return EINVAL;
	if(loop_state_read(loop)!=LOOP_STATE_UNBOUND)return EBUSY;
	if(loop->registered)return 0;
	loop_flag_write(&loop->autoclear_pending,false);
	loop_flag_write(&loop->opened_once,false);
	__atomic_store_n(&loop->rescan_blocked,true,__ATOMIC_RELEASE);
	/* Keep an unbound device visible with a nonzero placeholder capacity;
	 * its media state and capacity are replaced when it is configured. */
	loop->disk.capacity=1;
	loop->disk.logical_block_size=BLOCK_SECTOR_SIZE;
	loop->disk.physical_block_size=BLOCK_SECTOR_SIZE;
	loop->disk.no_media=true;
	loop->disk.no_partition_scan=true;
	if((r=add_disk(&loop->disk)))return r;
	loop->registered=true;
	loop->disk.capacity=0;
	return 0;
}

static int loop_register_index_locked(unsigned index){
	if(index>=LOOP_LIMIT)return EINVAL;
	return loop_register_locked(loops+index);
}

static int loop_free_index_locked(bool create){
	for(unsigned i=0;i<LOOP_LIMIT;i++){
		bool busy;
		spinlock_lock(&loops[i].disk.lifetime_lock);
		busy=loops[i].disk.openers!=0||loops[i].file_users!=0||
			loops[i].disk.in_flight!=0;
		spinlock_unlock(&loops[i].disk.lifetime_lock);
		if(loops[i].registered&&loop_state_read(loops+i)==LOOP_STATE_UNBOUND&&!busy)
			return (int)i;
		if(create&&!loops[i].registered){
			int r=loop_register_locked(loops+i);
			if(r)return -r;
			return (int)i;
		}
	}
	return -ENOSPC;
}

static int loop_new_index_locked(void){
	for(unsigned i=0;i<LOOP_LIMIT;i++)if(!loops[i].registered){
		int r=loop_register_locked(loops+i);
		if(r)return -r;
		return (int)i;
	}
	return -ENOSPC;
}

bool loop_disk_open_allowed(gendisk*disk){
	loop_device*loop=disk?disk->private:NULL;
	if(!loop||disk->ops!=&loop_ops)return true;
	bool allowed;
	mutex_lock_uninterruptible(&loop_lock);
	allowed=loop_state_read(loop)!=LOOP_STATE_RUNDOWN&&
		loop_state_read(loop)!=LOOP_STATE_REMOVING;
	mutex_unlock(&loop_lock);
#ifdef CONFIG_FULL_SELFTEST
	if(allowed)blk_test_hook_call(&open_test_hook,disk);
#endif
	return allowed;
}

static int loop_open_reserve(gendisk*disk){
	loop_device*loop=disk?disk->private:NULL;
	int r=0;
	if(!loop||disk->ops!=&loop_ops)return EINVAL;
	mutex_lock_uninterruptible(&loop_lock);
#ifdef CONFIG_FULL_SELFTEST
	blk_test_hook_call(&open_test_hook,disk);
#endif
	spinlock_lock(&disk->lifetime_lock);
	if(!disk->registered||disk->removing||loop_state_read(loop)==LOOP_STATE_CONFIGURING||
		loop_state_read(loop)==LOOP_STATE_RUNDOWN||loop_state_read(loop)==LOOP_STATE_REMOVING)
		r=ENXIO;
	else if(disk->openers==UINT_MAX||disk->file_openers==UINT_MAX||
		loop->file_users==UINT_MAX)
		r=EOVERFLOW;
	else{
		disk->openers++;
		disk->file_openers++;
		loop->file_users++;
		if(loop_state_read(loop)==LOOP_STATE_BOUND)
			loop_flag_write(&loop->opened_once,true);
	}
	spinlock_unlock(&disk->lifetime_lock);
	mutex_unlock(&loop_lock);
	return r;
}

static int loop_rescan_allowed(gendisk*disk){
	loop_device*loop=disk?disk->private:NULL;
	if(!loop||disk->ops!=&loop_ops)return 0;
	return __atomic_load_n(&loop->rescan_blocked,__ATOMIC_ACQUIRE)?ENODEV:0;
}

static int loop_geometry(file*backing,const struct loop_device_config*config,
	unsigned*block_out,uint64_t*bytes_out);
static size_t loop_backing_direct_alignment(file*backing);
static bool loop_dio_valid(file*backing,uint64_t offset,unsigned block);
static void loop_set_disk_limits(loop_device*loop,file*backing,
	unsigned block,bool direct);

static int loop_validate_backing(file*backing,gendisk*target){
	file*at=backing;
	for(unsigned depth=0;at&&depth<LOOP_LIMIT;depth++){
		gendisk*disk=blk_file_disk(at);
		loop_device*loop;
		if(!disk||disk->ops!=&loop_ops)break;
		if(disk==target)return EBADF;
		loop=disk->private;
		if(!loop||loop_state_read(loop)!=LOOP_STATE_BOUND)return EINVAL;
		if(!loop->backing)return loop->private_copy?0:EINVAL;
		at=loop->backing;
	}
	if(at&&blk_file_disk(at)&&blk_file_disk(at)->ops==&loop_ops)return EBADF;
	return 0;
}

static int loop_set_capacity(const char*name){
	loop_device*loop;
	struct loop_device_config config;
	unsigned block;
	uint64_t bytes;
	int r;
	mutex_lock_uninterruptible(&loop_lock);
	if(!(loop=loop_find_locked(name))||loop_state_read(loop)!=LOOP_STATE_BOUND||
		!loop->backing){
		mutex_unlock(&loop_lock);
		return ENXIO;
	}
	config=(struct loop_device_config){
		.backing=loop->backing,
		.offset_bytes=loop->offset,
		.size_limit_bytes=loop->size_limit,
		.logical_block_bytes=loop->block,
		.partscan=loop->partscan,
	};
	if((r=loop_geometry(loop->backing,&config,&block,&bytes))){
		mutex_unlock(&loop_lock);
		return r;
	}
	loop->bytes=bytes;
	spinlock_lock(&loop->disk.lifetime_lock);
	loop->disk.capacity=bytes/BLOCK_SECTOR_SIZE;
	spinlock_unlock(&loop->disk.lifetime_lock);
	blk_disk_notify_change(&loop->disk);
	mutex_unlock(&loop_lock);
	return 0;
}

static int loop_submit(gendisk*d,bio*b){
	loop_device*loop=d?d->private:NULL;
	file*backing=NULL;
	uint8_t*private_data;
	uint64_t base,bytes;
	bool read_only,direct,private_copy;
	size_t direct_alignment=0;
	if(unlikely(!loop||!b))RET(EINVAL);
	mutex_lock_uninterruptible(&loop_lock);
	if(unlikely(loop_state_read(loop)!=LOOP_STATE_BOUND||
		(!loop->backing&&!loop->private_copy))){
		mutex_unlock(&loop_lock);
		RET(ENXIO);
	}
	if(unlikely(loop->private_copy&&!loop->private_data)){
		mutex_unlock(&loop_lock);
		RET(EIO);
	}
	if(unlikely(b->sector>UINT64_MAX/BLOCK_SECTOR_SIZE)){
		mutex_unlock(&loop_lock);
		RET(EOVERFLOW);
	}
	private_copy=loop->private_copy;
	private_data=loop->private_data;
	if(!private_copy)backing=file_ref(loop->backing);
	base=loop->offset;
	bytes=loop->bytes;
	read_only=loop->disk.read_only;
	direct=loop->direct_io;
	if(direct)direct_alignment=loop->disk.minimum_io_size?:BLOCK_SECTOR_SIZE;
	mutex_unlock(&loop_lock);
	uint64_t offset;
	int error=0;
	if(b->sector>UINT64_MAX/BLOCK_SECTOR_SIZE||
		base>UINT64_MAX-b->sector*BLOCK_SECTOR_SIZE){
		if(backing)file_unref(backing);
		RET(EOVERFLOW);
	}
	offset=base+b->sector*BLOCK_SECTOR_SIZE;
	if(!b->bytes||offset>bytes||b->bytes>bytes-offset)error=EIO;
	else if(b->op==BIO_WRITE&&read_only)error=EROFS;
	else if(direct&&((offset%direct_alignment)||b->bytes%direct_alignment))
		error=EINVAL;
	for(size_t i=0;!error&&i<b->vec_count;i++){
		if(private_copy){
			if(b->op==BIO_WRITE)memcpy(private_data+offset,
				bio_vec_data(&b->vecs[i]),b->vecs[i].len);
			else memcpy(bio_vec_data(&b->vecs[i]),private_data+offset,
				b->vecs[i].len);
		}else if(direct&&((uintptr_t)bio_vec_data(&b->vecs[i])%direct_alignment||
			b->vecs[i].len%direct_alignment))error=EINVAL;
		else if(b->op==BIO_WRITE){
			error=direct?file_pwrite_direct(backing,(off_t)offset,
				bio_vec_data(&b->vecs[i]),b->vecs[i].len):
				file_pwrite(backing,(off_t)offset,bio_vec_data(&b->vecs[i]),
				b->vecs[i].len);
		}else error=direct?file_pread_direct(backing,(off_t)offset,
			bio_vec_data(&b->vecs[i]),b->vecs[i].len):file_pread(backing,
			(off_t)offset,bio_vec_data(&b->vecs[i]),b->vecs[i].len);
		offset+=b->vecs[i].len;
	}
	if(backing)file_unref(backing);
	bio_endio(b,error);
	return 0;
}

static int loop_private_reserve(size_t bytes){
	int r=0;
	spinlock_lock(&loop_private_memory_lock);
	if(bytes>LOOP_PRIVATE_COPY_MAX||loop_private_memory>
		LOOP_PRIVATE_COPY_MAX-bytes)r=ENOMEM;
	else loop_private_memory+=bytes;
	spinlock_unlock(&loop_private_memory_lock);
	return r;
}

static void loop_private_release(size_t bytes){
	spinlock_lock(&loop_private_memory_lock);
	if(loop_private_memory>=bytes)loop_private_memory-=bytes;
	spinlock_unlock(&loop_private_memory_lock);
}

static bool loop_private_source_stable(file*backing){
	unsigned seals;
	if(!backing||backing->type!=FILE_NORMAL||
		!(backing->flags&FILE_READ)||(backing->flags&FILE_WRITE))return false;
	if(backing->fs&&has_bit(backing->fs->mount_flags,MS_RDONLY))return true;
	if(!shmem_file_is(backing)||shmem_get_seals(backing,&seals))return false;
	return (seals&(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW))==
		(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW);
}

static int loop_make_private_copy(const struct loop_device_config*config,
	uint64_t bytes,uint8_t**data_out,size_t*reserved_out,
	file_read_guard**guard_out){
	file_read_guard*guard=NULL;
	uint8_t*data=NULL,*scratch=NULL;
	size_t source_size;
	size_t reserved=(size_t)bytes;
	int r=0;
	if(!config||!config->backing||!data_out||!reserved_out||!guard_out)return EINVAL;
	*data_out=NULL,*reserved_out=0,*guard_out=NULL;
	if((r=file_read_guard_acquire(config->backing,&guard)))return r;
	if(!loop_private_source_stable(config->backing)){r=EACCES;goto out;}
	if(file_get_size(config->backing,&source_size)){r=EIO;goto out;}
	if(source_size%LOOP_MIN_BLOCK||source_size!=bytes){r=EINVAL;goto out;}
	if(config->offset_bytes||config->size_limit_bytes||config->direct_io||
		(config->logical_block_bytes&&config->logical_block_bytes!=LOOP_MIN_BLOCK)||
		!bytes||bytes>LOOP_PRIVATE_COPY_MAX||bytes>SIZE_MAX){r=EINVAL;goto out;}
	if((r=loop_private_reserve(reserved)))goto out;
	if(!(data=vmalloc(reserved))){
		r=ENOMEM;
		loop_private_release(reserved);
		goto out;
	}
	if(!(scratch=malloc(MIN((size_t)LOOP_COPY_CHUNK,reserved)))){
		r=ENOMEM;
		vfree(data),data=NULL;
		loop_private_release(reserved);
		goto out;
	}
	for(size_t offset=0;offset<reserved;){
		size_t chunk=MIN((size_t)LOOP_COPY_CHUNK,reserved-offset);
		if((r=file_pread(config->backing,(off_t)offset,scratch,chunk)))break;
		memcpy(data+offset,scratch,chunk);
		offset+=chunk;
	}
	free(scratch);
	if(r){
		vfree(data),data=NULL;
		loop_private_release(reserved);
	}else *data_out=data,*reserved_out=reserved,*guard_out=guard,guard=NULL;
out:
	if(guard)file_read_guard_release(guard);
	return r;
}

/* May drop the final filesystem reference; always call without loop_lock. */
static void loop_config_state_release(loop_config_state*state){
	if(!state)return;
	if(state->private_data)vfree(state->private_data);
	if(state->private_bytes)loop_private_release(state->private_bytes);
	if(state->private_guard)file_read_guard_release(state->private_guard);
	if(state->backing)file_unref(state->backing);
	memzero(state,sizeof(*state));
}

static int loop_flush(gendisk*d){
	loop_device*loop=d?d->private:NULL;
	if(unlikely(!loop))RET(ENODEV);
	/* private_copy is a volatile RAM store: fsync orders the guest view but
	 * detach or power loss intentionally discards it. */
	if(loop->private_copy)return 0;
	return EOPNOTSUPP;
}

static bool loop_flush_supported(gendisk*d){
	loop_device*loop=d?d->private:NULL;
	return loop&&loop->private_copy;
}

static int loop_reset(gendisk*d,bool extended_verify){
	(void)extended_verify;
	return d&&d->private?0:EINVAL;
}

static void loop_close_release(gendisk*d);
static int loop_status64(loop_device*loop,struct loop_info64*info){
	if(!loop||!info)return EINVAL;
	mutex_lock_uninterruptible(&loop_lock);
	if(loop_state_read(loop)!=LOOP_STATE_BOUND){
		mutex_unlock(&loop_lock);
		return ENXIO;
	}
	memzero(info,sizeof(*info));
	info->lo_number=(uint32_t)(loop-loops);
	info->lo_device=loop->backing&&loop->backing->fs?loop->backing->fs->dev:0;
	info->lo_inode=loop->backing?loop->backing->ino:0;
	info->lo_rdevice=loop->backing?loop->backing->rdev:0;
	info->lo_offset=loop->offset;
	info->lo_sizelimit=loop->size_limit;
	info->lo_flags=(loop->disk.read_only?LO_FLAGS_READ_ONLY:0)|
		(loop_flag_read(&loop->autoclear)?LO_FLAGS_AUTOCLEAR:0)|
		(loop->partscan?LO_FLAGS_PARTSCAN:0)|
		(loop->direct_io?LO_FLAGS_DIRECT_IO:0);
	memcpy(info->lo_file_name,loop->file_name,sizeof(info->lo_file_name));
	mutex_unlock(&loop_lock);
	return 0;
}

static int loop_info64_to_old(const struct loop_info64*info64,
	struct loop_info*old){
	memzero(old,sizeof(*old));
	old->lo_number=(int)info64->lo_number;
	old->lo_device=(__kernel_old_dev_t)info64->lo_device;
	old->lo_inode=(unsigned long)info64->lo_inode;
	old->lo_rdevice=(__kernel_old_dev_t)info64->lo_rdevice;
	old->lo_offset=(int)info64->lo_offset;
	old->lo_flags=(int)info64->lo_flags;
	memcpy(old->lo_name,info64->lo_file_name,sizeof(old->lo_name));
	if(old->lo_device!=info64->lo_device||old->lo_inode!=info64->lo_inode||
	   old->lo_rdevice!=info64->lo_rdevice||old->lo_offset!=info64->lo_offset)
		return EOVERFLOW;
	return 0;
}

static int loop_apply_status(loop_device*loop,const struct loop_info64*info){
	struct loop_device_config config;
	unsigned block;
	uint64_t bytes;
	int r;
	if(!loop||!info)return EINVAL;
	if(info->lo_encrypt_type!=LO_CRYPT_NONE||info->lo_encrypt_key_size>LO_KEY_SIZE)
		return EINVAL;
	if(info->lo_offset>INT64_MAX||info->lo_sizelimit>INT64_MAX)return EOVERFLOW;
	mutex_lock_uninterruptible(&loop_lock);
	if(loop_state_read(loop)!=LOOP_STATE_BOUND){r=ENXIO;goto out;}
	config=(struct loop_device_config){
		.backing=loop->backing,
		.offset_bytes=info->lo_offset,
		.size_limit_bytes=info->lo_sizelimit,
		.read_only=loop->disk.read_only,
		.autoclear=!!(info->lo_flags&LO_FLAGS_AUTOCLEAR),
		.partscan=loop->partscan||!!(info->lo_flags&LO_FLAGS_PARTSCAN),
		.direct_io=loop->direct_io,
		.logical_block_bytes=loop->block,
	};
	if((r=loop_geometry(loop->backing,&config,&block,&bytes)))goto out;
	if(config.direct_io&&!loop_dio_valid(loop->backing,config.offset_bytes,block))
		config.direct_io=false;
	loop->offset=config.offset_bytes;
	loop->size_limit=config.size_limit_bytes;
	loop->bytes=bytes;
	if(loop_flag_read(&loop->autoclear)!=config.autoclear)
		loop_flag_write(&loop->autoclear_pending,false);
	loop_flag_write(&loop->autoclear,config.autoclear);
	loop->partscan=config.partscan;
	loop->direct_io=config.direct_io;
	loop_set_disk_limits(loop,loop->backing,block,loop->direct_io);
	spinlock_lock(&loop->disk.lifetime_lock);
	loop->disk.capacity=bytes/BLOCK_SECTOR_SIZE;
	loop->disk.read_only=config.read_only;
	loop->disk.no_partition_scan=!config.partscan;
	spinlock_unlock(&loop->disk.lifetime_lock);
	memcpy(loop->file_name,info->lo_file_name,sizeof(loop->file_name));
	loop->file_name[sizeof(loop->file_name)-1]=0;
	blk_disk_notify_change(&loop->disk);
	loop_object_changed(loop->disk.name,"Backing");
	loop_object_changed(loop->disk.name,"State");
	r=0;
out:
	mutex_unlock(&loop_lock);
	if(!r&&config.partscan&&loop->disk.capacity)
		(void)blk_rescan_partitions(&loop->disk);
	return r;
}

static int loop_ioctl(gendisk*d,file*fo,uint64_t action,uint64_t value,
	mm_struct*mm,intn_t*result){
	loop_device*loop=d?d->private:NULL;
	struct loop_config config;
	struct loop_info64 info;
	file*backing=NULL;
	int r;
	if(!loop||!fo||!result)return EINVAL;
	if(action==LOOP_SET_FD){
		uint32_t fd=(uint32_t)value;
		if(fd>INT_MAX)return EBADF;
		if(!(backing=fd_get((int)fd)))return EBADF;
		config=(struct loop_config){.fd=fd};
		memzero(&config.info,sizeof(config.info));
		config.info.lo_flags=!(fo->flags&FILE_WRITE)?LO_FLAGS_READ_ONLY:0;
		struct loop_device_config internal={
			.backing=backing,
			.read_only=!!(config.info.lo_flags&LO_FLAGS_READ_ONLY)||
				!(backing->flags&FILE_WRITE)||!(fo->flags&FILE_WRITE),
			/* Linux promotes an O_DIRECT backing to effective DIO.  The
			 * configure path applies the capability check and clears the
			 * flag when the file cannot actually do DIO. */
			.direct_io=has_bit(backing->flags,FILE_DIRECT),
		};
		r=loop_configure_slot((unsigned)(loop-loops),&internal,NULL,0);
		file_unref(backing);
		return r;
	}
	if(action==LOOP_CONFIGURE){
		if(!mm)return EFAULT;
		if(value>UINTN_MAX||mm_copy_from_user(mm,&config,(uintn_t)value,
			sizeof(config)))return EFAULT;
		if(config.info.lo_encrypt_type!=LO_CRYPT_NONE||
			config.info.lo_encrypt_key_size>LO_KEY_SIZE||
			(config.info.lo_flags&~LOOP_CONFIGURE_SETTABLE_FLAGS))return EINVAL;
		if(config.info.lo_offset>INT64_MAX||config.info.lo_sizelimit>INT64_MAX)
			return EOVERFLOW;
		if(config.fd>INT_MAX)return EBADF;
		if(!(backing=fd_get((int)config.fd)))return EBADF;
		struct loop_device_config internal={
			.backing=backing,
			.offset_bytes=config.info.lo_offset,
			.size_limit_bytes=config.info.lo_sizelimit,
			.read_only=!!(config.info.lo_flags&LO_FLAGS_READ_ONLY)||
				!(backing->flags&FILE_WRITE)||!(fo->flags&FILE_WRITE),
			.autoclear=!!(config.info.lo_flags&LO_FLAGS_AUTOCLEAR),
			.partscan=!!(config.info.lo_flags&LO_FLAGS_PARTSCAN),
			.direct_io=!!(config.info.lo_flags&LO_FLAGS_DIRECT_IO)||
				has_bit(backing->flags,FILE_DIRECT),
			.logical_block_bytes=config.block_size,
		};
		memcpy(internal.file_name,config.info.lo_file_name,
			sizeof(internal.file_name));
		r=loop_configure_slot((unsigned)(loop-loops),&internal,NULL,0);
		file_unref(backing);
		return r;
	}
	if(action==LOOP_CLR_FD){
		bool queue=false;
		mutex_lock_uninterruptible(&loop_lock);
		if(loop_state_read(loop)!=LOOP_STATE_BOUND)r=ENXIO;
		else{
			loop_flag_write(&loop->autoclear,true);
			if(loop->file_users<=1){
				loop_state_write(loop,LOOP_STATE_RUNDOWN);
				loop_flag_write(&loop->autoclear_pending,
					loop_flag_read(&loop->opened_once));
				queue=!loop->file_users;
			}
			r=0;
		}
		mutex_unlock(&loop_lock);
		if(queue)queue_delayed_work(system_wq,&loop_autoclear_work,1);
		return r;
	}
	if(action==LOOP_GET_STATUS64||action==LOOP_GET_STATUS){
		if(!mm)return EFAULT;
		r=loop_status64(loop,&info);
		if(r)return r;
		if(action==LOOP_GET_STATUS64)
			return mm_copy_to_user(mm,(uintn_t)value,&info,sizeof(info))?EFAULT:0;
		struct loop_info old;
		if((r=loop_info64_to_old(&info,&old)))return r;
		return mm_copy_to_user(mm,(uintn_t)value,&old,sizeof(old))?EFAULT:0;
	}
	if(action==LOOP_SET_STATUS64||action==LOOP_SET_STATUS){
		if(!mm)return EFAULT;
		if(!(fo->flags&FILE_WRITE)&&!ns_capable(NULL,NS_CAP_SYS_ADMIN))return EPERM;
		if(value>UINTN_MAX)return EFAULT;
		if(action==LOOP_SET_STATUS64){
			if(mm_copy_from_user(mm,&info,(uintn_t)value,sizeof(info)))return EFAULT;
		}else{
			struct loop_info old;
			if(mm_copy_from_user(mm,&old,(uintn_t)value,sizeof(old)))return EFAULT;
			memzero(&info,sizeof(info));
			info.lo_number=old.lo_number;
			info.lo_device=old.lo_device;
			info.lo_inode=old.lo_inode;
			info.lo_rdevice=old.lo_rdevice;
			if(old.lo_offset<0)return EOVERFLOW;
			info.lo_offset=(uint64_t)old.lo_offset;
			info.lo_flags=old.lo_flags;
			memcpy(info.lo_file_name,old.lo_name,sizeof(old.lo_name));
		}
		return loop_apply_status(loop,&info);
	}
	if(action==LOOP_SET_CAPACITY){
		if(!(fo->flags&FILE_WRITE)&&!ns_capable(NULL,NS_CAP_SYS_ADMIN))return EPERM;
		return loop_set_capacity(loop->disk.name);
	}
	if(action==LOOP_SET_DIRECT_IO){
		bool enabled=value!=0;
		if(!(fo->flags&FILE_WRITE)&&!ns_capable(NULL,NS_CAP_SYS_ADMIN))return EPERM;
		mutex_lock_uninterruptible(&loop_lock);
		if(loop_state_read(loop)!=LOOP_STATE_BOUND||!loop->backing)r=ENXIO;
		else if(enabled&&!loop_dio_valid(loop->backing,loop->offset,loop->block))
			r=EINVAL;
		else if(enabled&&(r=file_fsync(loop->backing,0,INT64_MAX,false)));
		else{
			loop->direct_io=enabled;
			loop_set_disk_limits(loop,loop->backing,loop->block,enabled);
			blk_disk_notify_change(&loop->disk);
			loop_object_changed(loop->disk.name,"Backing");
			r=0;
		}
		mutex_unlock(&loop_lock);
		return r;
	}
	if(action==LOOP_CHANGE_FD){
		uint32_t fd=(uint32_t)value;
		file*old=NULL;
		struct loop_device_config geometry;
		unsigned block;
		uint64_t old_bytes,new_bytes;
		if(fd>INT_MAX)return EBADF;
		if(!(backing=fd_get((int)fd)))return EBADF;
		mutex_lock_uninterruptible(&loop_lock);
		if(loop_state_read(loop)!=LOOP_STATE_BOUND||!loop->backing)r=ENXIO;
		else if(!loop->disk.read_only||
			backing->type!=loop->backing->type||!(backing->flags&FILE_READ))r=EINVAL;
		else if((r=loop_validate_backing(backing,&loop->disk)));
		else{
			geometry=(struct loop_device_config){
				.backing=loop->backing,
				.offset_bytes=loop->offset,
				.size_limit_bytes=loop->size_limit,
				.logical_block_bytes=loop->block,
			};
			r=loop_geometry(loop->backing,&geometry,&block,&old_bytes);
			if(!r){
				geometry.backing=backing;
				r=loop_geometry(backing,&geometry,&block,&new_bytes);
			}
			if(!r&&old_bytes/BLOCK_SECTOR_SIZE!=new_bytes/BLOCK_SECTOR_SIZE)
				r=EINVAL;
			if(!r)r=file_fsync(backing,0,INT64_MAX,false);
			if(!r){
				old=loop->backing;
				loop->backing=file_ref(backing);
				if(loop->direct_io&&!loop_dio_valid(backing,loop->offset,loop->block)){
					loop->direct_io=false;
				}
				loop_set_disk_limits(loop,backing,loop->block,loop->direct_io);
				blk_disk_notify_change(&loop->disk);
				loop_object_changed(loop->disk.name,"Backing");
				r=0;
			}
		}
		mutex_unlock(&loop_lock);
		if(old)file_unref(old);
		file_unref(backing);
		return r;
	}
	if(action==LOOP_SET_BLOCK_SIZE){
		unsigned block=(unsigned)value;
		if(!(fo->flags&FILE_WRITE)&&!ns_capable(NULL,NS_CAP_SYS_ADMIN))
			return EPERM;
		if((r=blk_claim(&loop->disk,fo))!=0)return r;
		mutex_lock_uninterruptible(&loop_lock);
		if(loop_state_read(loop)!=LOOP_STATE_BOUND||!loop->backing)r=ENXIO;
		else if(value>UINT_MAX||!loop_block_valid(block))r=EINVAL;
		else if(loop->block==block)r=0;
		else if((r=file_fsync(loop->backing,0,INT64_MAX,false))==0){
			loop->block=block;
			if(loop->direct_io&&!loop_dio_valid(loop->backing,loop->offset,block))
				loop->direct_io=false;
			loop_set_disk_limits(loop,loop->backing,block,loop->direct_io);
			blk_disk_notify_change(&loop->disk);
			loop_object_changed(loop->disk.name,"Backing");
		}
		mutex_unlock(&loop_lock);
		blk_release(&loop->disk,fo);
		return r;
	}
	return ENOTTY;
}

static const block_device_operations loop_ops={
	.lower_gone=loop_lower_gone,
	.lower=loop_lower,
	.submit=loop_submit,
	.flush=loop_flush,
	.flush_supported=loop_flush_supported,
	.open_allowed=loop_disk_open_allowed,
	.open_reserve=loop_open_reserve,
	.close_release=loop_close_release,
	.rescan_allowed=loop_rescan_allowed,
	.reset=loop_reset,
	.ioctl=loop_ioctl,
};

static bool loop_block_valid(unsigned block){
	return block>=LOOP_MIN_BLOCK&&block<=LOOP_MAX_BLOCK&&
		!(block&(block-1));
}

static size_t loop_backing_direct_alignment(file*backing){
	if(!backing||!backing->ops||!backing->ops->direct_alignment)return 0;
	return backing->ops->direct_alignment(backing);
}

static bool loop_dio_valid(file*backing,uint64_t offset,unsigned block){
	size_t alignment=loop_backing_direct_alignment(backing);
	return alignment&&file_can_direct(backing)&&!(offset%alignment)&&
		block>=alignment&&!(block%alignment);
}

static void loop_set_disk_limits(loop_device*loop,file*backing,
	unsigned block,bool direct){
	gendisk*backing_disk=blk_file_disk(backing);
	size_t alignment=loop_backing_direct_alignment(backing);
	loop->disk.logical_block_size=block;
	loop->disk.physical_block_size=block;
	loop->disk.minimum_io_size=direct?(unsigned)alignment:0;
	loop->disk.io_align=direct?(unsigned)alignment:0;
	loop->disk.alignment_offset=0;
	loop->disk.max_raw_io_bytes=backing_disk?
		backing_disk->max_raw_io_bytes:0;
}

static int loop_geometry(file*backing,const struct loop_device_config*config,
	unsigned*block_out,uint64_t*bytes_out){
	size_t file_size;
	unsigned block=config->logical_block_bytes;
	uint64_t bytes;
	int r;
	if((r=file_get_size(backing,&file_size)))return r;
	if(!block)block=config->direct_io?
		(unsigned)loop_backing_direct_alignment(backing):LOOP_MIN_BLOCK;
	if(!block)block=LOOP_MIN_BLOCK;
	if(!loop_block_valid(block))return EINVAL;
	bytes=config->offset_bytes>=file_size?0:
		(uint64_t)file_size-config->offset_bytes;
	if(config->size_limit_bytes){
		bytes=MIN(bytes,config->size_limit_bytes);
	}
	if(config->offset_bytes>INT64_MAX)return EOVERFLOW;
	*block_out=block;
	*bytes_out=bytes;
	return 0;
}

static int loop_configure_prepare(const struct loop_device_config*config,
	loop_config_state*prepared){
	int r;
	if(!config||!config->backing||!prepared)return EINVAL;
	memzero(prepared,sizeof(*prepared));
	/* Geometry, copy and flush may read backing files mounted on other loops. */
	if((r=loop_geometry(config->backing,config,&prepared->block,
		&prepared->bytes)))goto fail;
	prepared->direct_io=config->direct_io;
	if(prepared->direct_io&&!loop_dio_valid(config->backing,
		config->offset_bytes,prepared->block))prepared->direct_io=false;
	if(config->private_copy&&
		(r=loop_make_private_copy(config,prepared->bytes,
			&prepared->private_data,&prepared->private_bytes,
			&prepared->private_guard)))goto fail;
	if(prepared->direct_io&&
		(r=file_fsync(config->backing,0,INT64_MAX,false)))goto fail;
	return 0;
fail:
	loop_config_state_release(prepared);
	return r;
}

static int loop_configure_prepare_locked(unsigned index,
	const struct loop_device_config*config,loop_config_state*prepared,
	char*name,size_t name_size){
	loop_device*loop=loops+index;
	int r;
	if(!config||!prepared)return EINVAL;
	if(loop_state_read(loop)!=LOOP_STATE_UNBOUND)return EBUSY;
	if((r=loop_validate_backing(config->backing,&loop->disk)))return r;
	if((r=loop_register_locked(loop)))return r;
	loop_state_write(loop,LOOP_STATE_CONFIGURING);
	loop->backing=config->private_copy?NULL:file_ref(config->backing);
	loop->offset=config->offset_bytes;
	loop->bytes=prepared->bytes;
	loop->size_limit=config->size_limit_bytes;
	loop->block=prepared->block;
	loop_flag_write(&loop->autoclear,config->autoclear);
	loop_flag_write(&loop->autoclear_pending,false);
	loop_flag_write(&loop->opened_once,loop->file_users>0);
	loop->partscan=config->partscan;
	loop->direct_io=prepared->direct_io;
	loop->private_copy=config->private_copy;
	loop->private_data=prepared->private_data;
	loop->private_bytes=prepared->private_bytes;
	loop->private_guard=prepared->private_guard;
	prepared->private_data=NULL;
	prepared->private_bytes=0;
	prepared->private_guard=NULL;
	__atomic_store_n(&loop->rescan_blocked,false,__ATOMIC_RELEASE);
	spinlock_lock(&loop->disk.lifetime_lock);
	loop->disk.capacity=prepared->bytes/BLOCK_SECTOR_SIZE;
	loop_set_disk_limits(loop,config->private_copy?NULL:config->backing,
		prepared->block,loop->direct_io);
	loop->disk.read_only=config->read_only;
	loop->disk.private_copy=config->private_copy;
	loop->disk.no_media=false;
	/* A new backing replaces one which may have gone. */
	loop->disk.gone=false;
	loop->disk.no_partition_scan=!config->partscan;
	spinlock_unlock(&loop->disk.lifetime_lock);
	memset(loop->file_name,0,sizeof(loop->file_name));
	if(config->file_name[0])memcpy(loop->file_name,config->file_name,
		MIN(sizeof(loop->file_name),sizeof(config->file_name)));
	if(!loop->file_name[0]&&config->backing->name[0])
		strlcpy(loop->file_name,config->backing->name,sizeof(loop->file_name));
	if(name)strlcpy(name,loop->disk.name,name_size);
	return 0;
}

static void loop_configure_rollback_locked(loop_device*loop,
	loop_config_state*released){
	if(!loop||!released)return;
	*released=(loop_config_state){
		.backing=loop->backing,
		.private_data=loop->private_data,
		.private_bytes=loop->private_bytes,
		.private_guard=loop->private_guard,
	};
	loop->backing=NULL;
	loop->private_data=NULL,loop->private_bytes=0;
	loop->private_copy=false;
	loop->private_guard=NULL;
	loop->offset=0;
	loop->bytes=0;
	loop->size_limit=0;
	loop->block=BLOCK_SECTOR_SIZE;
	loop_flag_write(&loop->autoclear,false);
	loop_flag_write(&loop->autoclear_pending,false);
	loop_flag_write(&loop->opened_once,false);
	loop->partscan=false;
	loop->direct_io=false;
	loop->sysfs_registered=false;
	__atomic_store_n(&loop->rescan_blocked,true,__ATOMIC_RELEASE);
	spinlock_lock(&loop->disk.lifetime_lock);
	loop->disk.capacity=0;
	loop_set_disk_limits(loop,NULL,BLOCK_SECTOR_SIZE,false);
	loop->disk.read_only=false;
	loop->disk.private_copy=false;
	loop->disk.write_caching=false;
	loop->disk.no_media=true;
	loop->disk.no_partition_scan=true;
	spinlock_unlock(&loop->disk.lifetime_lock);
	memset(loop->file_name,0,sizeof(loop->file_name));
	loop_state_write(loop,LOOP_STATE_UNBOUND);
}

static int loop_configure_finish(loop_device*loop,
	const struct loop_device_config*config,char*name,size_t name_size){
	loop_config_state released={0};
	int r=loop_sysfs_register(loop);
	mutex_lock_uninterruptible(&loop_lock);
	if(r||loop_state_read(loop)!=LOOP_STATE_CONFIGURING){
		loop_configure_rollback_locked(loop,&released);
		mutex_unlock(&loop_lock);
		loop_config_state_release(&released);
		return r?r:EBUSY;
	}
	loop->sysfs_registered=true;
	loop_flag_write(&loop->opened_once,loop->file_users>0);
	loop_state_write(loop,LOOP_STATE_BOUND);
	blk_disk_notify_change(&loop->disk);
	if(name)strlcpy(name,loop->disk.name,name_size);
	loop_object_configured(loop->disk.name);
	log_info("%s: offset %llu, %llu bytes, %u-byte sectors%s%s",
		loop->disk.name,(unsigned long long)loop->offset,
		(unsigned long long)loop->bytes,loop->block,
		config->read_only?", read-only":"",
		config->autoclear?", autoclear":"");
	mutex_unlock(&loop_lock);
	return 0;
}

int loop_configure(const struct loop_device_config*config,char*name,size_t name_size){
	loop_config_state prepared={0};
	unsigned index;
	int free_index;
	int r;
	if(!config||!config->backing)return EINVAL;
	if(config->private_copy){
		if(config->read_only||config->direct_io)return EINVAL;
	}else{
		if(config->backing->type!=FILE_NORMAL&&
		   config->backing->type!=FILE_BLOCK)return EINVAL;
		if(!config->read_only&&!(config->backing->flags&FILE_WRITE))return EACCES;
	}
	if((r=loop_configure_prepare(config,&prepared)))return r;
	mutex_lock_uninterruptible(&loop_lock);
	free_index=loop_free_index_locked(true);
	if(free_index<0){
		mutex_unlock(&loop_lock);
		loop_config_state_release(&prepared);
		return -free_index;
	}
	index=(unsigned)free_index;
	r=loop_configure_prepare_locked(index,config,&prepared,name,name_size);
	mutex_unlock(&loop_lock);
	if(r){
		loop_config_state_release(&prepared);
		return r;
	}
	r=loop_configure_finish(loops+index,config,name,name_size);
	if(!r&&config->partscan&&loops[index].disk.capacity)
		(void)blk_rescan_partitions(&loops[index].disk);
	return r;
}

int loop_configure_slot(unsigned index,const struct loop_device_config*config,
	char*name,size_t name_size){
	loop_config_state prepared={0};
	int r;
	if(!config||!config->backing||index>=LOOP_LIMIT)return EINVAL;
	if(config->private_copy){
		if(config->read_only||config->direct_io)return EINVAL;
	}else{
		if(config->backing->type!=FILE_NORMAL&&
		   config->backing->type!=FILE_BLOCK)return EINVAL;
		if(!config->read_only&&!(config->backing->flags&FILE_WRITE))return EACCES;
	}
	if((r=loop_configure_prepare(config,&prepared)))return r;
	mutex_lock_uninterruptible(&loop_lock);
	r=loop_configure_prepare_locked(index,config,&prepared,name,name_size);
	mutex_unlock(&loop_lock);
	if(r){
		loop_config_state_release(&prepared);
		return r;
	}
	r=loop_configure_finish(loops+index,config,name,name_size);
	if(!r&&config->partscan&&loops[index].disk.capacity)
		(void)blk_rescan_partitions(&loops[index].disk);
	return r;
}

static int loop_detach_locked(loop_device*loop,bool autoclear_owner){
	loop_config_state released={0};
	int remove_error=0;
	bool drop_sysfs=false;
	loop_state state=loop_state_read(loop);
	if(!loop||state==LOOP_STATE_UNBOUND)return ENODEV;
	if(state!=LOOP_STATE_BOUND&&state!=LOOP_STATE_RUNDOWN)return EBUSY;
	if(loop->detach_active||(!autoclear_owner&&state==LOOP_STATE_RUNDOWN))
		return EBUSY;
	loop->detach_active=true;
	spinlock_lock(&loop->disk.lifetime_lock);
	if(loop->file_users||loop->disk.openers||loop->disk.in_flight){
		spinlock_unlock(&loop->disk.lifetime_lock);
		loop->detach_active=false;
		return EBUSY;
	}
	spinlock_unlock(&loop->disk.lifetime_lock);
	if(blk_claimed(&loop->disk)){
		loop->detach_active=false;
		return EBUSY;
	}
	/* Mark rundown before dropping loop_lock.  Partition removal takes the
	 * partition lock and its I/O path takes loop_lock, so holding both here
	 * would invert the rescan lock order. */
	if(state==LOOP_STATE_BOUND)loop_state_write(loop,LOOP_STATE_RUNDOWN);
	__atomic_store_n(&loop->rescan_blocked,true,__ATOMIC_RELEASE);
	mutex_unlock(&loop_lock);
	/* Rescans publish and free partition pointers under this lock. */
	remove_error=mutex_lock(&loop->disk.partition_lock);
	if(!remove_error){
		for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++){
			gendisk*part=loop->disk.partitions[i];
			bool part_busy;
			if(!part)continue;
			spinlock_lock(&part->lifetime_lock);
			part_busy=part->openers!=0||part->in_flight!=0;
			spinlock_unlock(&part->lifetime_lock);
			if(part_busy||blk_range_claimed(part,0,part->capacity)){
				remove_error=EBUSY;
				break;
			}
		}
		for(unsigned i=0;!remove_error&&i<BLOCK_MAX_PARTITIONS;i++){
			gendisk*part=loop->disk.partitions[i];
			if(!part)continue;
			if((remove_error=blk_del_disk_locked(part)))break;
			loop->disk.partitions[i]=NULL;
			free(part);
		}
		mutex_unlock(&loop->disk.partition_lock);
	}
#ifdef CONFIG_FULL_SELFTEST
	blk_test_hook_call(&detach_test_hook,&loop->disk);
#endif
	mutex_lock_uninterruptible(&loop_lock);
	if(remove_error){
		if(state==LOOP_STATE_BOUND)
			__atomic_store_n(&loop->rescan_blocked,false,__ATOMIC_RELEASE);
		loop_state_write(loop,state);
		loop->detach_active=false;
		return remove_error;
	}
	released.backing=loop->backing;
	released.private_data=loop->private_data;
	released.private_bytes=loop->private_bytes;
	released.private_guard=loop->private_guard;
	loop->backing=NULL;
	loop_flag_write(&loop->autoclear,false);
	loop_flag_write(&loop->autoclear_pending,false);
	loop_flag_write(&loop->opened_once,false);
	loop->private_data=NULL,loop->private_bytes=0;
	loop->private_copy=false;
	loop->private_guard=NULL;
	loop->partscan=false;
	loop->direct_io=false;
	loop->offset=0;
	loop->bytes=0;
	loop->size_limit=0;
	drop_sysfs=loop->sysfs_registered;
	loop->block=BLOCK_SECTOR_SIZE;
	memset(loop->file_name,0,sizeof(loop->file_name));
	spinlock_lock(&loop->disk.lifetime_lock);
	loop->disk.capacity=0;
	loop_set_disk_limits(loop,NULL,BLOCK_SECTOR_SIZE,false);
	loop->disk.read_only=false;
	loop->disk.private_copy=false;
	loop->disk.write_caching=false;
	loop->disk.no_media=true;
	loop->disk.no_partition_scan=true;
	spinlock_unlock(&loop->disk.lifetime_lock);
	blk_disk_notify_change(&loop->disk);
	if(drop_sysfs||released.backing||released.private_data||
		released.private_bytes||
		released.private_guard){
		mutex_unlock(&loop_lock);
		if(drop_sysfs)loop_sysfs_unregister(loop);
		loop_config_state_release(&released);
		mutex_lock_uninterruptible(&loop_lock);
	}
	loop->sysfs_registered=false;
	loop_state_write(loop,LOOP_STATE_UNBOUND);
	loop->detach_active=false;
	return 0;
}

int loop_detach(const char*name){
	loop_device*loop;
	int r=ENODEV;
	mutex_lock_uninterruptible(&loop_lock);
	if((loop=loop_find_locked(name))){
		char disk_name[FILE_NAME_MAX];
		strlcpy(disk_name,loop->disk.name,sizeof(disk_name));
		if(!(r=loop_detach_locked(loop,false)))
			loop_object_unconfigured(disk_name);
	}
	mutex_unlock(&loop_lock);
	return r;
}

int loop_resize(const char*name,uint64_t size_limit_bytes){
	struct loop_device_config config;
	loop_device*loop;
	unsigned block;
	uint64_t bytes;
	int r;
	mutex_lock_uninterruptible(&loop_lock);
	if(!(loop=loop_find_locked(name))){r=ENODEV;goto out;}
	if(loop->private_copy){r=EOPNOTSUPP;goto out;}
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++)if(loop->disk.partitions[i]){
		r=EBUSY;goto out;
	}
	config=(struct loop_device_config){
		.backing=loop->backing,
		.offset_bytes=loop->offset,
		.size_limit_bytes=size_limit_bytes,
		.logical_block_bytes=loop->block,
		.partscan=loop->partscan,
	};
	if((r=loop_geometry(loop->backing,&config,&block,&bytes)))goto out;
	loop->size_limit=size_limit_bytes;
	loop->bytes=bytes;
	spinlock_lock(&loop->disk.lifetime_lock);
	loop->disk.capacity=bytes/BLOCK_SECTOR_SIZE;
	spinlock_unlock(&loop->disk.lifetime_lock);
	blk_disk_notify_change(&loop->disk);
	loop_object_changed(loop->disk.name,"Backing");
	loop_object_changed(loop->disk.name,"State");
out:
	mutex_unlock(&loop_lock);
	return r;
}

int loop_set_flags(const char*name,bool autoclear,bool direct_io){
	loop_device*loop;
	int r=0;
	mutex_lock_uninterruptible(&loop_lock);
	if(!(loop=loop_find_locked(name))||loop_state_read(loop)!=LOOP_STATE_BOUND)r=ENODEV;
	else if(direct_io&&loop->private_copy)r=EOPNOTSUPP;
	else if(direct_io&&!loop_dio_valid(loop->backing,loop->offset,loop->block))
		r=EINVAL;
	else if(direct_io&&(r=file_fsync(loop->backing,0,INT64_MAX,false)));
	else{
		if(loop_flag_read(&loop->autoclear)!=autoclear)
			loop_flag_write(&loop->autoclear_pending,false);
		loop_flag_write(&loop->autoclear,autoclear);
		loop->direct_io=direct_io;
			loop_set_disk_limits(loop,loop->private_copy?NULL:loop->backing,
				loop->block,direct_io);
		blk_disk_notify_change(&loop->disk);
		loop_object_changed(loop->disk.name,"Backing");
	}
	mutex_unlock(&loop_lock);
	return r;
}

int loop_backing_info(const char*name,struct loop_backing_info*out){
	loop_device*loop;
	if(!out)return EINVAL;
	mutex_lock_uninterruptible(&loop_lock);
	loop=loop_find_locked(name);
	if(loop){
		*out=(struct loop_backing_info){
			.configured=true,
			.offset_bytes=loop->offset,
			.size_limit_bytes=loop->size_limit,
			.read_only=loop->disk.read_only,
			.autoclear=loop_flag_read(&loop->autoclear),
			.partscan=loop->partscan,
			.direct_io=loop->direct_io,
			.private_copy=loop->private_copy,
			.logical_block_bytes=loop->block,
		};
	}else{
		memset(out,0,sizeof(*out));
		out->logical_block_bytes=LOOP_MIN_BLOCK;
	}
	mutex_unlock(&loop_lock);
	return 0;
}

static void loop_autoclear_workfn(work_struct*work){
	bool retry=false;
	(void)work;
	mutex_lock_uninterruptible(&loop_lock);
	for(unsigned i=0;i<LOOP_LIMIT;i++){
		loop_device*loop=loops+i;
		if((loop_state_read(loop)!=LOOP_STATE_BOUND&&
			loop_state_read(loop)!=LOOP_STATE_RUNDOWN)||
			!loop_flag_read(&loop->autoclear)||
			!loop_flag_read(&loop->autoclear_pending)||
			!loop_flag_read(&loop->opened_once))continue;
		unsigned openers,in_flight,file_users;
		spinlock_lock(&loop->disk.lifetime_lock);
		openers=loop->disk.openers;
		in_flight=loop->disk.in_flight;
		spinlock_unlock(&loop->disk.lifetime_lock);
		file_users=loop->file_users;
		if(file_users||openers||in_flight){
			if(!file_users)retry=true;
			continue;
		}
		if(blk_claimed(&loop->disk)){
			retry=true;
			continue;
		}
		if(loop_detach_locked(loop,true))
			retry=true;
		else loop_object_unconfigured(loop->disk.name);
	}
	mutex_unlock(&loop_lock);
	if(retry)queue_delayed_work(system_wq,&loop_autoclear_work,100);
}

static void loop_close_release(gendisk*d){
	loop_device*loop=d?d->private:NULL;
	bool queue=false;
	if(!loop||d->ops!=&loop_ops)return;
	mutex_lock_uninterruptible(&loop_lock);
	spinlock_lock(&d->lifetime_lock);
	WARN_ON(!d->openers);
	if(d->openers)d->openers--;
	WARN_ON(!d->file_openers);
	if(d->file_openers)d->file_openers--;
	spinlock_unlock(&d->lifetime_lock);
	WARN_ON(!loop->file_users);
	if(loop->file_users)loop->file_users--;
	if(!loop->file_users){
		loop_state state=loop_state_read(loop);
		if((state==LOOP_STATE_BOUND||state==LOOP_STATE_RUNDOWN)&&
			loop_flag_read(&loop->autoclear)&&
			loop_flag_read(&loop->opened_once)){
			if(state==LOOP_STATE_BOUND)
				loop_state_write(loop,LOOP_STATE_RUNDOWN);
			loop_flag_write(&loop->autoclear_pending,true);
			queue=true;
		}
	}
	mutex_unlock(&loop_lock);
	if(queue)queue_delayed_work(system_wq,&loop_autoclear_work,1);
}

static int control_ioctl(file*fo,uint64_t command,uint64_t value,mm_struct*mm,
	intn_t*result){
	int index;
	int64_t requested;
	(void)fo;(void)mm;
	if(!result)return EINVAL;
	*result=0;
	mutex_lock_uninterruptible(&loop_lock);
	switch(command){
	case LOOP_CTL_GET_FREE:
		index=loop_free_index_locked(true);
		mutex_unlock(&loop_lock);
		if(index<0)return -index;
		*result=index;
		return 0;
	case LOOP_CTL_ADD:
		requested=(int32_t)value;
		if(requested<0){
			index=loop_new_index_locked();
			if(index<0){
				mutex_unlock(&loop_lock);
				return -index;
			}
		}else{
			if((unsigned)requested>=LOOP_LIMIT){
				mutex_unlock(&loop_lock);
				return EINVAL;
			}
			if(loops[requested].registered){
				mutex_unlock(&loop_lock);
				return EEXIST;
			}
			if((index=loop_register_index_locked((unsigned)requested))){
				mutex_unlock(&loop_lock);
				return index;
			}
			index=requested;
		}
		mutex_unlock(&loop_lock);
		*result=index;
		return 0;
	case LOOP_CTL_REMOVE:
		requested=(int32_t)value;
		if(requested<0||(unsigned)requested>=LOOP_LIMIT){
			mutex_unlock(&loop_lock);
			return EINVAL;
		}
		index=(int)requested;
		if(!loops[index].registered){
			mutex_unlock(&loop_lock);
			return ENODEV;
		}
		spinlock_lock(&loops[index].disk.lifetime_lock);
		bool openers=loops[index].disk.openers!=0||loops[index].file_users!=0;
		spinlock_unlock(&loops[index].disk.lifetime_lock);
		if(loop_state_read(loops+index)!=LOOP_STATE_UNBOUND||openers){
			mutex_unlock(&loop_lock);
			return EBUSY;
		}
		loop_device*removed=loops+(int)value;
		bool drop_sysfs=removed->sysfs_registered;
		removed->sysfs_registered=false;
		loop_state_write(removed,LOOP_STATE_REMOVING);
		mutex_unlock(&loop_lock);
#ifdef CONFIG_FULL_SELFTEST
		blk_test_hook_call(&remove_test_hook,&removed->disk);
#endif
		if(drop_sysfs)loop_sysfs_unregister(removed);
		index=del_disk(&removed->disk);
		mutex_lock_uninterruptible(&loop_lock);
		if(index){
			loop_state_write(removed,LOOP_STATE_UNBOUND);
			mutex_unlock(&loop_lock);
			return index;
		}
		removed->registered=false;
		loop_state_write(removed,LOOP_STATE_UNBOUND);
		mutex_unlock(&loop_lock);
		return 0;
	default:
		mutex_unlock(&loop_lock);
		return ENOSYS;
	}
}

static const file_operations control_operations={.ioctl=control_ioctl};

static void loop_init(void){
#ifdef CONFIG_FULL_SELFTEST
	blk_test_hook_init(&sysfs_read_test_hook);
	blk_test_hook_init(&detach_test_hook);
	blk_test_hook_init(&open_test_hook);
	blk_test_hook_init(&remove_test_hook);
#endif
	for(unsigned i=0;i<LOOP_LIMIT;i++){
		loop_device*loop=loops+i;
		memzero(loop,sizeof(*loop));
		blk_queue_init(&loop->queue);
		snprintf(loop->disk.name,sizeof(loop->disk.name),"loop%u",i);
		loop->disk.dev=makedev(LOOP_MAJOR,i*256U);
		loop->disk.queue=&loop->queue;
		loop->disk.ops=&loop_ops;
		loop->disk.private=loop;
	}
	int error=devfs_register("loop-control",FILE_CHAR,makedev(10,237),0600,
		&control_operations,NULL);
	if(error)log_warn("cannot register /dev/loop-control: %s",strerror(error));
}

KERNEL_CONSTRUCTOR(loop_init);
