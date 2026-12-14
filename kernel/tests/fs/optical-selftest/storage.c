/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"optical-test.h"
#include<kernel/mm/writeback.h>

static int submit(gendisk*disk,bio*request){
	optical_fixture*fixture=disk->private;
	if(request->op!=BIO_READ){
		fixture->writes++;
		return EROFS;
	}
	fixture->reads++;
	fixture->read_bytes+=request->bytes;
	if(fixture->fail_reads)return EIO;
	uint64_t offset=request->sector*BLOCK_SECTOR_SIZE;
	if(offset+request->bytes>fixture->highest_device_read)
		fixture->highest_device_read=offset+request->bytes;
	if(fixture->fail_after&&(offset>=fixture->fail_after||request->bytes>fixture->fail_after-offset))
		return fixture->read_error?:EIO;
	if(offset>fixture->size||request->bytes>fixture->size-offset)return EIO;
	if(offset%disk->logical_block_size||request->bytes%disk->logical_block_size)return EINVAL;
	for(size_t i=0;i<request->vec_count;i++){
		memcpy(request->vecs[i].data,fixture->data+(size_t)offset,request->vecs[i].len);
		offset+=request->vecs[i].len;
	}
	bio_endio(request,0);
	return 0;
}

static const block_device_operations operations={.submit=submit};

int optical_fixture_init(optical_fixture*fixture,unsigned logical_block){
	memzero(fixture,sizeof(*fixture));
	fixture->size=OPTICAL_TEST_BLOCK*OPTICAL_TEST_BLOCKS;
	fixture->data=zalloc(fixture->size);
	if(!fixture->data)return ENOMEM;
	blk_queue_init(&fixture->queue);
	spinlock_init(&fixture->disk.claim_lock);
	spinlock_init(&fixture->disk.lifetime_lock);
	strlcpy(fixture->disk.name,"optical-selftest",sizeof(fixture->disk.name));
	fixture->disk.capacity=fixture->size/BLOCK_SECTOR_SIZE;
	fixture->disk.logical_block_size=logical_block;
	fixture->disk.queue=&fixture->queue;
	fixture->disk.ops=&operations;
	fixture->disk.private=fixture;
	fixture->disk.registered=true;
	fixture->disk.read_only=true;
	/* The fixture is an isolated kernel-owned volatile medium. */
	fixture->disk.private_copy=true;
	return 0;
}

void optical_fixture_destroy(optical_fixture*fixture){
	free(fixture->data);
	fixture->data=NULL;
}

int optical_test_mount_open(optical_fixture*fixture,const char*type,optical_test_mount*mount){
	memzero(mount,sizeof(*mount));
	fs_driver*driver=fs_driver_lookup(type);
	if(!driver)return ENODEV;
	mount->fs=filesystem_new();
	mount->root=file_new();
	if(!mount->fs||!mount->root){
		optical_test_mount_close(mount);
		return ENOMEM;
	}
	mount->fs->drv=driver;
	mount->fs->source=&fixture->disk;
	mount->root->fs=filesystem_ref(mount->fs);
	mount->root->type=FILE_FOLDER;
	mount->root->flags=FILE_READ;
	return driver->fs_mount(mount->fs,mount->root);
}

void optical_test_mount_close(optical_test_mount*mount){
	if(!mount)return;
	if(mount->root)file_unref(mount->root),mount->root=NULL;
	if(mount->fs){
		(void)writeback_global_sync_scope(mount->fs);
		filesystem_unref(mount->fs),mount->fs=NULL;
	}
	memzero(mount,sizeof(*mount));
}

void optical_test_le16(void*data,uint16_t value){
	uint8_t*bytes=data;
	bytes[0]=(uint8_t)value;
	bytes[1]=(uint8_t)(value>>8);
}

void optical_test_le32(void*data,uint32_t value){
	uint8_t*bytes=data;
	for(unsigned i=0;i<4;i++)bytes[i]=(uint8_t)(value>>(8*i));
}

void optical_test_le64(void*data,uint64_t value){
	uint8_t*bytes=data;
	for(unsigned i=0;i<8;i++)bytes[i]=(uint8_t)(value>>(8*i));
}

uint8_t optical_test_pattern(uint64_t offset){
	return (uint8_t)(offset*13+7+(offset>>11));
}
