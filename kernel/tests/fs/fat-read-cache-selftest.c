/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat-selftest/fat-selftest-private.h"
#undef TAG
#define TAG "fat-read-cache-test"
#include<kernel/tests/selftest.h>
#include<stdio.h>

#define READ_TEST_CLUSTERS 257U

typedef struct counted_read_disk{
	fat_test_disk backing;
	const block_device_operations*backend;
	fat_super*super;
	unsigned table_reads;
	unsigned data_reads;
	bool fail_table;
	bool fail_data;
}counted_read_disk;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int counted_submit(gendisk*disk,bio*request){
	counted_read_disk*fixture=container_of((fat_test_disk*)disk->private,counted_read_disk,backing);
	if(request->bytes>128U*1024U)return E2BIG;
	if(request->op==BIO_READ){
		fat_super*sb=fixture->super;
		uint64_t offset=request->sector*BLOCK_SECTOR_SIZE;
		uint64_t first=((uint64_t)sb->first_fat_sector+(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
		bool table=offset>=first&&offset-first<(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
		if(table)fixture->table_reads++;
		else fixture->data_reads++;
		if((table&&fixture->fail_table)||(!table&&fixture->fail_data))return EIO;
	}
	return fixture->backend->submit(disk,request);
}

static const block_device_operations counted_ops={.submit=counted_submit};

static uint32_t physical_cluster(uint32_t first,unsigned index){
	return first+index+(index>=128?3:0);
}

static uint8_t payload_byte(size_t offset){
	unsigned cluster=offset/BLOCK_SECTOR_SIZE,byte=offset%BLOCK_SECTOR_SIZE;
	if(byte<4)return (uint8_t)(cluster>>(byte*8));
	return (uint8_t)(cluster*37+byte*13);
}

static bool payload_matches(const uint8_t*bytes,size_t offset,size_t length){
	for(size_t i=0;i<length;i++)if(bytes[i]!=payload_byte(offset+i))return false;
	return true;
}

static __attribute__((noinline)) void read_suite(fat_kind kind,unsigned sectors_per_cluster){
	counted_read_disk*fixture=zalloc(sizeof(*fixture));
	fat_test_mount*mount=zalloc(sizeof(*mount));
	file*fo=NULL;
	uint8_t*buffer=NULL,*sector=malloc(BLOCK_SECTOR_SIZE);
	if(!fixture||!mount||!check(sector!=NULL,"allocate counted read sector buffer"))goto out;
	if(!check(!fat_test_disk_init(&fixture->backing,kind),"initialize counted FAT read storage"))goto out;
	if(sectors_per_cluster>1){
		int r=blk_read(&fixture->backing.disk,0,sector,BLOCK_SECTOR_SIZE);
		if(!check(!r,"read the fixture BPB before increasing its cluster size"))goto out;
		uint32_t first_data=32+2*fat_get_le32(sector+36);
		uint32_t total=first_data+((uint32_t)fixture->backing.disk.capacity-first_data)*sectors_per_cluster;
		sector[13]=(uint8_t)sectors_per_cluster;
		fat_put_le32(sector+32,total);
		fixture->backing.disk.capacity=total;
		if(!r)r=blk_write(&fixture->backing.disk,0,sector,BLOCK_SECTOR_SIZE);
		if(!check(!r,"prepare a valid FAT32 volume with4KiB clusters"))goto out;
	}
	if(!check(!fat_test_mount_open(&fixture->backing,mount),"mount counted read fixture"))goto out;
	if(!check(!fat_test_create(mount->root,"stream.bin",&fo),"create counted read file"))goto out;
	fat_super*sb=fat_file_super(fo);
	fat_node*node=fat_file_node(fo);
	uint32_t first=kind==FAT_KIND_12?341:kind==FAT_KIND_16?2047:1021;
	uint32_t eoc=kind==FAT_KIND_12?0x0fff:kind==FAT_KIND_16?0xffff:0x0fffffff;
	int r=0;
	size_t cluster_bytes=(size_t)BLOCK_SECTOR_SIZE*sectors_per_cluster;
	for(unsigned i=0;i<READ_TEST_CLUSTERS&&!r;i++){
		uint32_t cluster=physical_cluster(first,i),next=i+1==READ_TEST_CLUSTERS?eoc:physical_cluster(first,i+1);
		r=fat_entry_set(sb,cluster,next);
		for(unsigned part=0;part<sectors_per_cluster&&!r;part++){
			for(size_t byte=0;byte<BLOCK_SECTOR_SIZE;byte++)sector[byte]=payload_byte((size_t)i*cluster_bytes+part*BLOCK_SECTOR_SIZE+byte);
			r=fat_raw_write(sb,fat_cluster_offset(sb,cluster)+part*BLOCK_SECTOR_SIZE,sector,BLOCK_SECTOR_SIZE);
		}
	}
	node->start=first,node->size=READ_TEST_CLUSTERS*cluster_bytes;
	if(!r)r=fat_dir_update(node);
	if(!r)r=fat_flush_media(sb);
	if(!check(!r,"prepare a fragmented chain crossing FAT table-window boundaries"))goto out;
	sb->read_only=true;
	fixture->super=sb;
	fixture->backend=fixture->backing.disk.ops;
	fixture->backing.disk.ops=&counted_ops;
	buffer=malloc(node->size);
	if(!check(buffer!=NULL,"allocate independent data verification buffer"))goto out;
	bool correct=true;
	for(size_t offset=0;offset<node->size;offset+=4096){
		size_t length=MIN((size_t)4096,node->size-offset),done=0;
		if(file_read(fo,buffer+offset,length,&done)||done!=length)correct=false;
	}
	check(correct&&payload_matches(buffer,0,node->size),"sequential segmented reads preserve every payload byte across fragmentation");
	check(fixture->table_reads<=5,"sequential segments share FAT windows instead of repeating prefix block reads");
	check(fixture->data_reads<=((node->size+4095)/4096)+1,"each segmented request combines physically adjacent clusters into one data transfer");
	size_t seek=sectors_per_cluster>1?1024:17;
	fo->pos=(off_t)seek;
	fixture->data_reads=fixture->table_reads=0;
	size_t done=0;
	r=file_read(fo,buffer,node->size-seek,&done);
	check(!r&&done==node->size-seek&&payload_matches(buffer,seek,done),"a backward seek resets the inode cursor and preserves unaligned data");
	check(fixture->data_reads<=node->size/(128U*1024U)+4&&fixture->table_reads<=5,
		"large reads combine contiguous extents within the strict backend transfer limit");
	fo->pos=node->size-BLOCK_SECTOR_SIZE;
	check(!file_read(fo,buffer,BLOCK_SECTOR_SIZE,&done)&&done==BLOCK_SECTOR_SIZE&&
		payload_matches(buffer,node->size-BLOCK_SECTOR_SIZE,done),"later seeks advance from the saved immutable cluster position");
	uint64_t generation=sb->media_generation;
	sb->media_generation=blk_disk_media_generation(&fixture->backing.disk)+1;
	unsigned transfers=fixture->data_reads+fixture->table_reads;
	fo->pos=node->size-BLOCK_SECTOR_SIZE;
	check(file_read(fo,buffer,BLOCK_SECTOR_SIZE,&done)==ESTALE&&done==0&&
		fixture->data_reads+fixture->table_reads==transfers,"cached hits reject changed media before any data transfer");
	sb->media_generation=generation;
	fixture->fail_data=true;
	check(file_read(fo,buffer,BLOCK_SECTOR_SIZE,&done)==EIO&&done==0,"data I/O errors do not expose stale buffer contents as successful reads");
	fixture->fail_data=false;
	fo->pos=(off_t)cluster_bytes;
	node->read_cluster=0;
	size_t entry=kind==FAT_KIND_12?first+first/2:first*(kind==FAT_KIND_16?2:4);
	sector_t at=sb->first_fat_sector+entry/BLOCK_SECTOR_SIZE;
	r=blk_read(sb->disk,at,sector,BLOCK_SECTOR_SIZE);
	if(!r)r=blk_write_owner(sb->disk,at,sector,BLOCK_SECTOR_SIZE,sb);
	check(!r,"a backing write invalidates the table sector before fault injection");
	fixture->fail_table=true;
	check(file_read(fo,buffer,BLOCK_SECTOR_SIZE,&done)==EIO&&done==0,"table refill errors propagate without inventing the next cluster");
	fixture->fail_table=false;
	sb->read_only=false;
	r=fat_entry_set(sb,first,eoc);
	sb->read_only=true;
	fo->pos=0,node->read_cluster=0;
	check(!r&&file_read(fo,buffer,2*cluster_bytes,&done)==EIO&&done==cluster_bytes&&
		payload_matches(buffer,0,done),"truncated chains report an error while retaining the completed valid prefix");
out:
	if(fixture&&fixture->backend)fixture->backing.disk.ops=fixture->backend;
	if(fo)file_unref(fo);
	if(mount&&mount->fs)fat_test_mount_close(mount);
	if(fixture)fat_test_disk_destroy(&fixture->backing);
	free(buffer);
	free(sector);
	free(mount);
	free(fixture);
}

static int fat_read_cache_selftest(void){
	passed=failed=0;
	read_suite(FAT_KIND_12,1);
	read_suite(FAT_KIND_16,1);
	read_suite(FAT_KIND_32,1);
	read_suite(FAT_KIND_32,8);
	log_info("FAT read cache self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(fat_read_cache,"fat-read-cache","immutable FAT chain and transfer batching",fat_read_cache_selftest,SELFTEST_DEFAULT);

static int fat_create_batch(void){
	fat_test_disk*disk=zalloc(sizeof(*disk));
	fat_test_mount mount={0};
	uint8_t boot[BLOCK_SECTOR_SIZE];
	file*fo=NULL;
	int r=ENOMEM;
	if(!disk)return r;
	if((r=fat_test_disk_init(disk,FAT_KIND_16)))goto out;
	if((r=blk_read(&disk->disk,0,boot,sizeof(boot))))goto out;
	fat_put_le16(boot+17,1024);
	if((r=blk_write(&disk->disk,0,boot,sizeof(boot))))goto out;
	if((r=fat_test_mount_open(disk,&mount)))goto out;
	uint64_t before=disk->disk.write_ops;
	for(unsigned i=0;i<1000;i++){
		char name[13];
		snprintf(name,sizeof(name),"F%04u.TXT",i);
		if((r=fat_test_create(mount.root,name,&fo)))break;
		file_unref(fo),fo=NULL;
	}
	if(!r)r=file_sync(mount.root);
	uint64_t writes=disk->disk.write_ops-before;
	log_info("FAT 1000 creates and fsync: %"FMT_U64" device writes",writes);
	if(!r&&writes>100){
		log_error("FAIL: FAT 1000 creates and fsync exceed 100 device writes");
		r=EIO;
	}
	int close_error=fat_test_mount_close(&mount);
	if(!r)r=close_error;
out:
	fat_test_disk_destroy(disk);
	free(disk);
	return r;
}
REGISTER_DRIVER_SELFTEST(fat_create_batch,"fat-create-batch","FAT directory write coalescing",fat_create_batch,SELFTEST_DEFAULT);
