/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* File-backed block devices, attached through /dev/loop-control. */

#define TAG "loop"
#include<kernel/storage/block.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include<kernel/task/sync.h>
#include<linux/aux-loop.h>

#define LOOP_MAJOR 7
#define LOOP_LIMIT 16U
/* ISO images are read in CD sectors so El Torito and UDF see their own geometry. */
#define LOOP_ISO_BLOCK 2048U

typedef struct loop_device{
	gendisk disk;
	request_queue queue;
	file*backing;
	size_t bytes;
	bool used;
}loop_device;

static mutex loop_lock;
static loop_device loops[LOOP_LIMIT];

static int loop_submit(gendisk*d,bio*b){
	loop_device*loop=d?d->private:NULL;
	if(unlikely(!loop||!b))RET(EINVAL);
	if(unlikely(b->sector>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	uint64_t offset=b->sector*BLOCK_SECTOR_SIZE;
	int error=0;
	if(offset>loop->bytes||b->bytes>loop->bytes-offset)error=EIO;
	else if(b->op==BIO_WRITE&&loop->disk.read_only)error=EROFS;
	for(size_t i=0;!error&&i<b->vec_count;i++){
		if(b->op==BIO_WRITE)error=file_pwrite(loop->backing,(off_t)offset,b->vecs[i].data,b->vecs[i].len);
		else error=file_pread(loop->backing,(off_t)offset,b->vecs[i].data,b->vecs[i].len);
		offset+=b->vecs[i].len;
	}
	bio_endio(b,error);
	return 0;
}

static int loop_flush(gendisk*d){
	(void)d;
	return 0;
}

static int loop_reset(gendisk*d,bool extended_verify){
	(void)extended_verify;
	return d&&d->private?0:EINVAL;
}

static const block_device_operations loop_ops={
	.submit=loop_submit,
	.flush=loop_flush,
	.reset=loop_reset,
};

static bool iso_name(const char*path){
	size_t length=strlen(path);
	return length>4&&!strcasecmp(path+length-4,".iso");
}

static int loop_attach(aux_loop_request*request){
	file*backing=NULL;
	size_t bytes=0;
	bool read_only=request->flags&AUX_LOOP_READ_ONLY;
	request->path[sizeof(request->path)-1]=0;
	int error=file_open(NULL,&backing,request->path,read_only?FILE_READ:FILE_RW);
	if(error)return error;
	if((error=file_get_size(backing,&bytes))||bytes<BLOCK_SECTOR_SIZE){
		file_close(backing);
		return error?:EINVAL;
	}
	unsigned block=iso_name(request->path)&&!(bytes%LOOP_ISO_BLOCK)?LOOP_ISO_BLOCK:BLOCK_SECTOR_SIZE;
	mutex_lock_uninterruptible(&loop_lock);
	unsigned index;
	for(index=0;index<LOOP_LIMIT&&loops[index].used;index++);
	if(index==LOOP_LIMIT){
		mutex_unlock(&loop_lock);
		file_close(backing);
		return ENOSPC;
	}
	loop_device*loop=loops+index;
	memset(loop,0,sizeof(*loop));
	blk_queue_init(&loop->queue);
	loop->backing=backing;
	loop->bytes=bytes-bytes%block;
	snprintf(loop->disk.name,sizeof(loop->disk.name),"loop%u",index);
	/* Partitions take the minors after their disk. */
	loop->disk.dev=makedev(LOOP_MAJOR,index*256U);
	loop->disk.capacity=loop->bytes/BLOCK_SECTOR_SIZE;
	loop->disk.logical_block_size=block;
	loop->disk.physical_block_size=block;
	loop->disk.read_only=read_only;
	loop->disk.queue=&loop->queue;
	loop->disk.ops=&loop_ops;
	loop->disk.private=loop;
	loop->used=true;
	if((error=add_disk(&loop->disk))){
		loop->used=false;
		mutex_unlock(&loop_lock);
		file_close(backing);
		return error;
	}
	strlcpy(request->name,loop->disk.name,sizeof(request->name));
	mutex_unlock(&loop_lock);
	log_info(
		"%s: %s, %zu bytes, %u-byte sectors%s",
		request->name,request->path,loop->bytes,block,read_only?", read-only":""
	);
	return 0;
}

static int loop_detach(aux_loop_request*request){
	int error=ENOENT;
	request->name[sizeof(request->name)-1]=0;
	mutex_lock_uninterruptible(&loop_lock);
	for(unsigned i=0;i<LOOP_LIMIT;i++){
		loop_device*loop=loops+i;
		if(!loop->used||strcmp(loop->disk.name,request->name))continue;
		if(!(error=del_disk(&loop->disk))){
			file_close(loop->backing);
			loop->used=false;
		}
		break;
	}
	mutex_unlock(&loop_lock);
	return error;
}

static int control_ioctl(file*fo,uint64_t command,uint64_t value,mm_struct*mm,intn_t*result){
	(void)fo;
	if(!mm||!result||value>UINTN_MAX)return EFAULT;
	*result=0;
	if(command!=AUX_LOOP_ATTACH&&command!=AUX_LOOP_DETACH)return ENOTTY;
	aux_loop_request*request=malloc(sizeof(*request));
	if(!request)return ENOMEM;
	int error=mm_copy_from_user(mm,request,(uintn_t)value,sizeof(*request))?EFAULT:0;
	if(!error&&request->version!=AUX_LOOP_CONTROL_VERSION)error=EPROTONOSUPPORT;
	if(!error)error=command==AUX_LOOP_ATTACH?loop_attach(request):loop_detach(request);
	if(!error&&command==AUX_LOOP_ATTACH&&mm_copy_to_user(mm,(uintn_t)value,request,sizeof(*request)))
		error=EFAULT;
	free(request);
	return error;
}

static const file_operations control_operations={.ioctl=control_ioctl};

static void loop_init(void){
	mutex_init(&loop_lock,"loop");
	int error=devfs_register("loop-control",FILE_CHAR,makedev(10,237),0600,&control_operations,NULL);
	if(error)log_warn("cannot register /dev/loop-control: %s",strerror(error));
}

KERNEL_CONSTRUCTOR(loop_init);
