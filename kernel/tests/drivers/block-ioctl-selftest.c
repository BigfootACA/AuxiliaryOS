/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "block-ioctl-test"
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/storage/block.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/block/block-partition-private.h"

typedef struct geom_test_disk{
	gendisk disk;
	request_queue queue;
}geom_test_disk;

static int geom_submit(gendisk*disk,bio*b){
	(void)disk;
	bio_endio(b,0);
	return 0;
}

static int geom_flush(gendisk*disk){
	(void)disk;
	return 0;
}

static const block_device_operations geom_ops={
	.submit=geom_submit,
	.flush=geom_flush,
};

static bool geom_disk_init(geom_test_disk*test,const char*name,dev_t dev,
	unsigned logical,unsigned physical,unsigned minimum_io,unsigned alignment,
	sector_t blocks){
	memzero(test,sizeof(*test));
	blk_queue_init(&test->queue);
	strlcpy(test->disk.name,name,sizeof(test->disk.name));
	test->disk.dev=dev;
	test->disk.capacity=blocks;
	test->disk.logical_block_size=logical;
	test->disk.physical_block_size=physical;
	test->disk.minimum_io_size=minimum_io;
	test->disk.alignment_offset=alignment;
	test->disk.no_partition_scan=true;
	test->disk.queue=&test->queue;
	test->disk.ops=&geom_ops;
	test->disk.private=test;
	return add_disk(&test->disk)==0;
}

static bool geom_ioctl(const char*path,uint64_t request,unsigned*out){
	const uintn_t address=0x13000000U;
	mm_struct*mm=mm_new();
	file*fo=NULL;
	intn_t result=-1;
	unsigned value=0;
	bool ok=false;
	if(!mm)return false;
	if(mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)!=0)
		goto out;
	if(file_open(NULL,&fo,path,FILE_READ)!=0)goto out;
	if(file_ioctl(fo,request,address,mm,&result)!=0)goto out;
	if(mm_copy_from_user(mm,&value,address,sizeof(value))!=0)goto out;
	if(out)*out=value;
	ok=true;
out:
	if(fo)file_unref(fo);
	mm_unref(mm);
	return ok;
}

static int block_ioctl_selftest(void){
	geom_test_disk *disk=NULL,*fallback=NULL,*minio=NULL;
	bool disk_added=false,fallback_added=false,minio_added=false;
	unsigned passed=0,failed=0,value=0;
	#define CHECK(condition,message) do{ \
		if(condition)passed++; \
		else{failed++;log_error("FAIL: %s",message);} \
	}while(0)
	disk=zalloc(sizeof(*disk));
	if(disk)disk_added=geom_disk_init(disk,"ioctl-geom",makedev(245,240),
		512,4096,0,0,1024);
	CHECK(disk_added,"create a 4096-byte physical block disk");
	if(!disk_added)goto out;
	CHECK(geom_ioctl("/dev/ioctl-geom",BLKPBSZGET,&value)&&value==4096U,
		"whole disk physical block size");
	CHECK(geom_ioctl("/dev/ioctl-geom",BLKALIGNOFF,&value)&&value==0U,
		"whole disk alignment offset");
	CHECK(!blk_partition_add(&disk->disk,0,8U,8U,"ioctl-aligned",NULL),
		"publish an aligned partition");
	CHECK(geom_ioctl("/dev/ioctl-geom1",BLKPBSZGET,&value)&&value==4096U,
		"partition physical block size");
	CHECK(geom_ioctl("/dev/ioctl-geom1",BLKALIGNOFF,&value)&&value==0U,
		"aligned partition alignment offset");
	CHECK(!blk_partition_add(&disk->disk,1,17U,8U,"ioctl-misaligned",NULL),
		"publish a misaligned partition");
	CHECK(geom_ioctl("/dev/ioctl-geom2",BLKPBSZGET,&value)&&value==4096U,
		"misaligned partition physical block size");
	CHECK(geom_ioctl("/dev/ioctl-geom2",BLKALIGNOFF,&value)&&value==3584U,
		"misaligned partition alignment offset");
	fallback=zalloc(sizeof(*fallback));
	if(fallback)fallback_added=geom_disk_init(fallback,"ioctl-geom-fallback",
		makedev(245,250),4096,0,0,0,128);
	CHECK(fallback_added,"create a disk without physical geometry");
	if(!fallback_added)goto out;
	CHECK(geom_ioctl("/dev/ioctl-geom-fallback",BLKPBSZGET,&value)&&value==4096U,
		"fallback whole disk physical block size");
	CHECK(geom_ioctl("/dev/ioctl-geom-fallback",BLKALIGNOFF,&value)&&value==0U,
		"fallback whole disk alignment offset");
	CHECK(!blk_partition_add(&fallback->disk,0,8U,8U,"ioctl-fallback",NULL),
		"publish a partition without parent physical geometry");
	CHECK(geom_ioctl("/dev/ioctl-geom-fallback1",BLKPBSZGET,&value)&&value==4096U,
		"fallback partition physical block size");
	CHECK(geom_ioctl("/dev/ioctl-geom-fallback1",BLKALIGNOFF,&value)&&value==0U,
		"fallback partition alignment offset");
	minio=zalloc(sizeof(*minio));
	if(minio)minio_added=geom_disk_init(minio,"ioctl-minio",makedev(245,220),
		512,4096,8192,0,1024);
	CHECK(minio_added,"create an 8192-byte minimum-IO disk");
	if(!minio_added)goto out;
	CHECK(geom_ioctl("/dev/ioctl-minio",BLKPBSZGET,&value)&&value==4096U,
		"minimum-IO whole disk physical block size");
	CHECK(geom_ioctl("/dev/ioctl-minio",BLKALIGNOFF,&value)&&value==0U,
		"minimum-IO whole disk alignment offset");
	CHECK(!blk_partition_add(&minio->disk,0,8U,8U,"ioctl-minio-offset",NULL),
		"publish a partition at 4096 bytes with 8192-byte minimum IO");
	CHECK(geom_ioctl("/dev/ioctl-minio1",BLKALIGNOFF,&value)&&value==4096U,
		"minimum-IO partition alignment uses max(physical, io_min)");
	CHECK(!blk_partition_add(&minio->disk,1,16U,8U,"ioctl-minio-aligned",NULL),
		"publish a partition aligned to the minimum IO size");
	CHECK(geom_ioctl("/dev/ioctl-minio2",BLKALIGNOFF,&value)&&value==0U,
		"minimum-IO aligned partition alignment offset");
out:
	if(minio_added)(void)del_disk(&minio->disk);
	if(fallback_added)(void)del_disk(&fallback->disk);
	if(disk_added)(void)del_disk(&disk->disk);
	free(minio);
	free(fallback);
	free(disk);
	#undef CHECK
	log_info("block ioctl self test: %u passed, %u failed",passed,failed);
	return failed?EINVAL:0;
}

REGISTER_DRIVER_SELFTEST(block_ioctl,"block-ioctl","block ioctl self test",
	block_ioctl_selftest,SELFTEST_DEFAULT);
