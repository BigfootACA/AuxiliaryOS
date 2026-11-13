/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Block subsystem self test
 *
 */

#define TAG "block-test"
#include<crc.h>
#include<fcntl.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task.h>
#include<kernel/task/fd.h>
#include<kernel/task/syscall.h>
#include<kernel/mm/vma.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/ipc/ipcbus.h>
#include"../../drivers/storage/block/block-partition-private.h"
#include"../../drivers/storage/nvme/nvme.h"
#include"../../uefi/loader/uefi_loader.h"
#undef TAG
#include"../fs/fat-selftest/fat-selftest-private.h"
#undef TAG
#define TAG "block-test"

extern int fat_probe_metadata(void*source,fs_volume_metadata*metadata);
#ifdef CONFIG_FULL_SELFTEST
extern void block_raw_write_test_set_hook(void(*hook)(void));
#endif

static size_t passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

typedef struct block_sync_fixture{
	gendisk disk;
	request_queue queue;
	unsigned flushes;
	bool fail_flush;
}block_sync_fixture;

static int block_sync_submit(gendisk*disk,bio*request){
	(void)disk;
	if(request->op==BIO_READ)for(size_t index=0;index<request->vec_count;index++)
		memzero(request->vecs[index].data,request->vecs[index].len);
	bio_endio(request,0);
	return 0;
}

static int block_sync_flush(gendisk*disk){
	block_sync_fixture*fixture=disk->private;
	fixture->flushes++;
	return fixture->fail_flush?EIO:0;
}

static const block_device_operations block_sync_ops={
	.submit=block_sync_submit,.flush=block_sync_flush,
};

static const file_operations block_no_direct_ops={0};

static void block_test_no_direct(void){
	task*current=task_current();
	fd_table*files=NULL,*old_files;
	file*fo=NULL;
	dev_t device=makedev(243,202);
	int fd,r;
	if(!current||!(files=fdtable_new())){
		check(false,"allocate unsupported direct I/O fixture");
		return;
	}
	r=devfs_register("no-direct-test",FILE_BLOCK,device,0600,&block_no_direct_ops,NULL);
	if(r){check(false,"register unsupported direct I/O fixture");goto done;}
	r=file_open(NULL,&fo,"/dev/no-direct-test",FILE_RW|FILE_DIRECT);
	check(r==EINVAL&&!fo,"block open rejects unsupported direct I/O");
	if(fo)file_unref(fo),fo=NULL;
	r=file_open(NULL,&fo,"/dev/no-direct-test",FILE_RW);
	if(r||!fo){check(false,"open unsupported direct I/O fixture");goto unregister;}
	old_files=current->files;current->files=files;
	fd=fd_install(fo,0,0);
	if(fd<0)check(false,"install unsupported direct I/O fixture");
	else{
		fo=NULL;
		check(syscall_dispatch(SYS_fcntl,fd,F_SETFL,O_DIRECT,0,0,0)==-EINVAL,
			"F_SETFL rejects unsupported block direct I/O");
		check(!(syscall_dispatch(SYS_fcntl,fd,F_GETFL,0,0,0,0)&O_DIRECT),
			"failed F_SETFL preserves block status flags");
		fd_close(fd);
	}
	current->files=old_files;
unregister:
	if(fo)file_unref(fo);
	devfs_unregister("no-direct-test",FILE_BLOCK,device);
done:
	fdtable_unref(files);
}

static void block_test_direct_sync(void){
	block_sync_fixture*fixture=zalloc(sizeof(*fixture));
	task*current=task_current();
	fd_table*files=NULL,*old_files=NULL;
	file*fo=NULL;
	char data[BLOCK_SECTOR_SIZE]={0};
	size_t written=0;
	int r,fd=-1;
	if(!fixture||!current||(files=fdtable_new())==NULL){
		check(false,"allocate block direct and sync fixture");
		goto done;
	}
	blk_queue_init(&fixture->queue);
	fixture->disk.queue=&fixture->queue;
	fixture->disk.ops=&block_sync_ops;
	fixture->disk.private=fixture;
	fixture->disk.capacity=16;
	fixture->disk.no_partition_scan=true;
	fixture->disk.dev=makedev(243,200);
	strlcpy(fixture->disk.name,"direct-sync-test",sizeof(fixture->disk.name));
	if(add_disk(&fixture->disk)){
		check(false,"publish block direct and sync fixture");
		goto done;
	}
	r=file_open(NULL,&fo,"/dev/direct-sync-test",FILE_RW|FILE_DIRECT);
	check(r==0&&fo&&has_bit(fo->flags,FILE_DIRECT),"open block device with direct I/O");
	if(fo)file_unref(fo),fo=NULL;
	r=file_open(NULL,&fo,"/dev/direct-sync-test",FILE_RW);
	check(r==0&&fo,"open block device for F_SETFL");
	if(!fo)goto done;
	old_files=current->files;current->files=files;
	fd=fd_install(fo,0,0);
	if(fd<0){current->files=old_files;check(false,"install block descriptor");goto done;}
	fo=NULL;
	r=syscall_dispatch(SYS_fcntl,fd,F_SETFL,O_DIRECT,0,0,0);
	check(r==0,"F_SETFL enables direct I/O on block device");
	check((syscall_dispatch(SYS_fcntl,fd,F_GETFL,0,0,0,0)&O_DIRECT)!=0,
		"F_GETFL reports block direct I/O");
	fo=fd_get(fd);
	if(fo){
		check(file_write_at(fo,1,data,sizeof(data),&written)==EINVAL,
			"direct block I/O rejects unaligned offset");
		check(file_write_at(fo,0,data,sizeof(data)-1,&written)==EINVAL,
			"direct block I/O rejects unaligned length");
		file_unref(fo);fo=NULL;
	}
	fd_close(fd);fd=-1;current->files=old_files;
	for(unsigned mode=0;mode<2;mode++){
		r=file_open(NULL,&fo,"/dev/direct-sync-test",FILE_RW|(mode?FILE_DSYNC:FILE_SYNC));
		if(r||!fo){check(false,"open synchronous block device");continue;}
		unsigned before=fixture->flushes;
		written=0;r=file_write(fo,data,sizeof(data),&written);
		check(!r&&written==sizeof(data)&&fixture->flushes==before+1,
			mode?"O_DSYNC block write flushes":"O_SYNC block write flushes");
		fixture->fail_flush=true;
		check(file_write_at(fo,0,data,sizeof(data),&written)==EIO,
			mode?"O_DSYNC block write reports flush error":"O_SYNC block write reports flush error");
		fixture->fail_flush=false;
		file_unref(fo);fo=NULL;
	}
done:
	if(fo)file_unref(fo);
	if(fd>=0){fd_close(fd);current->files=old_files;}
	if(files)fdtable_unref(files);
	if(fixture&&fixture->disk.registry_registered)del_disk(&fixture->disk);
	free(fixture);
}

static void block_test_direct_large_sector(void){
	block_sync_fixture*fixture=zalloc(sizeof(*fixture));
	task*current=task_current();
	mm_struct*mm=NULL,*old_mm=NULL;
	fd_table*files=NULL,*old_files=NULL;
	file*fo=NULL;
	int fd=-1,r;
	if(!fixture||!current||!(mm=mm_new())||!(files=fdtable_new())){
		check(false,"allocate large-sector direct I/O fixture");
		goto done;
	}
	blk_queue_init(&fixture->queue);
	fixture->disk.queue=&fixture->queue;
	fixture->disk.ops=&block_sync_ops;
	fixture->disk.private=fixture;
	fixture->disk.capacity=16;
	fixture->disk.logical_block_size=4096;
	fixture->disk.no_partition_scan=true;
	fixture->disk.dev=makedev(243,201);
	strlcpy(fixture->disk.name,"direct-large-test",sizeof(fixture->disk.name));
	if(add_disk(&fixture->disk)||mm_map_area(mm,0x39000000,8192,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)){
		check(false,"publish large-sector direct I/O fixture");
		goto done;
	}
	r=file_open(NULL,&fo,"/dev/direct-large-test",FILE_RW|FILE_DIRECT);
	if(r||!fo){check(false,"open large-sector direct disk");goto done;}
	old_mm=current->mm;old_files=current->files;
	current->mm=mm;current->files=files;
	fd=fd_install(fo,0,0);
	if(fd<0){check(false,"install large-sector direct disk");goto restore;}
	fo=NULL;
	check(syscall_dispatch(SYS_pwrite64,fd,0x39000000,4096,0,0,0)==4096,
		"aligned 4096-byte direct pwrite succeeds");
	check(syscall_dispatch(SYS_pread64,fd,0x39000000,4096,0,0,0)==4096,
		"aligned 4096-byte direct pread succeeds");
	check(syscall_dispatch(SYS_pwrite64,fd,0x39000001,4096,0,0,0)==-EINVAL,
		"direct pwrite rejects unaligned user address");
	check(syscall_dispatch(SYS_pwrite64,fd,0x39000000,512,0,0,0)==-EINVAL,
		"direct pwrite rejects short length");
	check(syscall_dispatch(SYS_pread64,fd,0x39000000,4096,512,0,0)==-EINVAL,
		"direct pread rejects unaligned offset");
	check(syscall_dispatch(SYS_write,fd,0x39000000,4096,0,0,0)==4096,
		"aligned 4096-byte direct write succeeds");
	check(syscall_dispatch(SYS_read,fd,0x39000000,4096,0,0,0)==4096,
		"aligned 4096-byte direct read succeeds");
	fd_close(fd);fd=-1;
restore:
	current->mm=old_mm;current->files=old_files;
done:
	if(fo)file_unref(fo);
	if(files)fdtable_unref(files);
	if(mm)mm_unref(mm);
	if(fixture&&fixture->disk.registry_registered)del_disk(&fixture->disk);
	free(fixture);
}

static void block_test_store_le32(uint8_t*data,uint32_t value){
	data[0]=(uint8_t)value;
	data[1]=(uint8_t)(value>>8);
	data[2]=(uint8_t)(value>>16);
	data[3]=(uint8_t)(value>>24);
}

static void block_test_store_le16(uint8_t*data,uint32_t value){
	data[0]=(uint8_t)value;
	data[1]=(uint8_t)(value>>8);
}

static void block_test_store_le64(uint8_t*data,uint64_t value){
	block_test_store_le32(data,(uint32_t)value);
	block_test_store_le32(data+4U,(uint32_t)(value>>32));
}

static void block_test_store_utf16_name(uint8_t*entry,const char*name){
	for(size_t i=0;name[i]&&i<36U;i++){
		entry[56U+i*2U]=(uint8_t)name[i];
		entry[57U+i*2U]=0;
	}
}

static void block_test_nvme_identity(void){
	static nvme_id_namespace namespace;
	blk_disk_identity identity;
	uint8_t descriptors[20];
	memzero(&namespace,sizeof(namespace));
	memzero(&identity,sizeof(identity));
	for(size_t i=0;i<16U;i++)namespace.namespace_guid[i]=(uint8_t)(0x11U+i);
	for(size_t i=0;i<8U;i++)namespace.eui64[i]=(uint8_t)(0x01U+i);
	nvme_namespace_identity(&identity,&namespace,NULL,0);
	check(!strcmp(identity.designator,
		"eui.1112131415161718191a1b1c1d1e1f20"),
		"prefer an NVMe namespace NGUID over EUI64");
	memzero(&identity,sizeof(identity));
	descriptors[0]=3U,descriptors[1]=16U;
	for(size_t i=0;i<16U;i++)descriptors[4U+i]=(uint8_t)i;
	nvme_namespace_identity(&identity,&namespace,descriptors,sizeof(descriptors));
	check(!strcmp(identity.designator,
		"uuid.00010203-0405-0607-0809-0a0b0c0d0e0f")&&
		identity.namespace_uuid[0]==0U&&identity.namespace_uuid[15]==15U&&
		identity.namespace_nguid[0]==0x11U&&identity.eui64[0]==1U,
		"prefer an NVMe namespace UUID and keep all three identifiers separate");
	memzero(&namespace,sizeof(namespace));
	for(size_t i=0;i<8U;i++)namespace.eui64[i]=(uint8_t)(0xa0U+i);
	memzero(&identity,sizeof(identity));
	nvme_namespace_identity(&identity,&namespace,NULL,0);
	check(!strcmp(identity.designator,"eui.a0a1a2a3a4a5a6a7"),
		"format an NVMe EUI64 as a udev eui identifier");
}

static void block_test_identity_lifetime(void){
	gendisk*parent=zalloc(sizeof(*parent)),*child=zalloc(sizeof(*child));
	if(!parent||!child){
		check(false,"allocate disk identity lifetime fixtures");
		free(child),free(parent);
		return;
	}
	child->parent=parent;
	check(blk_disk_identity_get(parent)!=NULL,"allocate a whole-disk identity");
	child->identity=parent->identity;
	blk_disk_identity_put(child);
	check(parent->identity!=NULL,"keep a parent identity owned by its shared partitions");
	blk_disk_identity_put(parent);
	check(parent->identity==NULL,"release an unpublished whole-disk identity");
	free(child),free(parent);
}

static __attribute__((noinline)) void block_test_partition_formats(void){
	gendisk*disk=NULL;
	uint8_t sector[BLOCK_SECTOR_SIZE]={0};
	uint8_t extended[BLOCK_SECTOR_SIZE]={0};
	uint8_t malformed[BLOCK_SECTOR_SIZE]={0};
	uint8_t fanout[BLOCK_SECTOR_SIZE]={0};
	int r;
	if(ramdisk_create("partition-format",makedev(241,32),32U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create partition-format fixture");
		return;
	}
	block_test_store_le32(sector+446U+8U,4U);
	block_test_store_le32(sector+446U+12U,4U);
	sector[446U+4U]=0x05U;
	sector[510U]=0x55U,sector[511U]=0xaaU;
	check(blk_write(disk,0,sector,sizeof(sector))==0,"write an extended MBR container");
	block_test_store_le32(extended+446U+8U,1U);
	block_test_store_le32(extended+446U+12U,2U);
	extended[446U+4U]=0x83U;
	block_test_store_le32(extended+446U+16U+8U,3U);
	block_test_store_le32(extended+446U+16U+12U,2U);
	extended[446U+16U+4U]=0x83U;
	check(blk_write(disk,4U,extended,sizeof(extended))==0,"write extended MBR logical entries");
	r=blk_parse_partitions(disk);
	check(r==0&&disk->partitions[0]&&disk->partitions[1],"discover extended MBR logical partitions");
	if(disk->partitions[0]&&disk->partitions[1])
		check(disk->partitions[0]->partition.start_lba==5U&&
			disk->partitions[1]->partition.start_lba==7U&&
			disk->partitions[0]->partition.number==1U&&
			disk->partitions[1]->partition.number==2U,
			"publish logical MBR geometry and duplicate-safe identity");
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++)if(disk->partitions[i])del_disk(disk->partitions[i]);
	del_disk(disk);

	if(ramdisk_create("partition-chain",makedev(241,33),32U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create partition-chain fixture");
		return;
	}
	block_test_store_le32(sector+446U+8U,4U);
	block_test_store_le32(sector+446U+12U,1U);
	sector[446U+4U]=0x05U;
	sector[510U]=0x55U,sector[511U]=0xaaU;
	check(blk_write(disk,0,sector,sizeof(sector))==0,"write a recursive MBR container");
	block_test_store_le32(malformed+446U+12U,1U);
	malformed[446U+4U]=0x05U;
	malformed[510U]=0x55U,malformed[511U]=0xaaU;
	check(blk_write(disk,4U,malformed,sizeof(malformed))==0,"write a self-referencing recursive MBR link");
	r=blk_parse_partitions(disk);
	log_debug("recursive MBR parse result: %d",r);
	check(r==ELOOP&&!disk->partitions[0],"bound a cyclic or over-deep MBR chain");
	del_disk(disk);

	if(ramdisk_create("partition-fanout",makedev(241,35),32U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create partition-fanout fixture");
		return;
	}
	block_test_store_le32(sector+446U+8U,4U);
	block_test_store_le32(sector+446U+12U,1U);
	sector[446U+4U]=0x05U;
	sector[510U]=0x55U,sector[511U]=0xaaU;
	check(blk_write(disk,0,sector,sizeof(sector))==0,"write a branching MBR container");
	for(uint32_t at=4U;at<10U;at++){
		memzero(fanout,sizeof(fanout));
		if(at<9U)for(unsigned slot=0;slot<4U;slot++){
			uint8_t*entry=fanout+446U+slot*16U;
			block_test_store_le32(entry+8U,1U);
			block_test_store_le32(entry+12U,1U);
			entry[4]=0x05U;
		}
		fanout[510U]=0x55U,fanout[511U]=0xaaU;
		check(blk_write(disk,at,fanout,sizeof(fanout))==0,"write an extended MBR fanout sector");
	}
	r=blk_parse_partitions(disk);
	check(r==ELOOP&&!disk->partitions[0],"bound the total work in a branching extended MBR");
	del_disk(disk);

	if(ramdisk_create("partition-malformed",makedev(241,34),32U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create partition-malformed fixture");
		return;
	}
	block_test_store_le32(sector+446U+8U,31U);
	block_test_store_le32(sector+446U+12U,8U);
	sector[446U+4U]=0x83U;
	sector[510U]=0x55U,sector[511U]=0xaaU;
	check(blk_write(disk,0,sector,sizeof(sector))==0,"write an out-of-range MBR entry");
	check(blk_parse_partitions(disk)==ERANGE&&!disk->partitions[0],"reject a logical partition beyond the disk");
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++)if(disk->partitions[i])del_disk(disk->partitions[i]);
	block_test_store_le32(sector+446U+8U,0xffffffffU);
	block_test_store_le32(sector+446U+12U,1U);
	sector[446U+4U]=0x05U;
	check(blk_write(disk,0,sector,sizeof(sector))==0,"write an out-of-range extended MBR link");
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++)if(disk->partitions[i])del_disk(disk->partitions[i]);
	r=blk_parse_partitions(disk);
	log_debug("overflowing MBR parse result: %d",r);
	check(r==ERANGE&&!disk->partitions[0],"bound an out-of-range extended MBR link");
	del_disk(disk);
}

typedef struct block_nvme_test{
	gendisk*disk;
	completion*start;
}block_nvme_test;

static int block_test_nvme_io(void*data){
	block_nvme_test*test=data;
	uint8_t written[BLOCK_SECTOR_SIZE],read[BLOCK_SECTOR_SIZE];
	int r;
	if((r=wait_for_completion(test->start))!=0)return r;
	for(unsigned iteration=0;iteration<128U;iteration++){
		memset(written,(int)(iteration+test->disk->dev),sizeof(written));
		if((r=blk_write(test->disk,32U,written,sizeof(written)))!=0)return r;
		if((r=blk_read(test->disk,32U,read,sizeof(read)))!=0)return r;
		if(memcmp(written,read,sizeof(written)))return EIO;
		task_yield();
	}
	return 0;
}

static __attribute__((noinline)) void block_test_nvme_concurrent(void){
	static const nvme_id_namespace identify={0};
	blk_disk_identity identity;
	block_nvme_test tests[2]={0};
	task*workers[2]={0};
	completion start;
	nvme_namespace invalid={0};
	unsigned launched=0;
	bool identities=true;
	int r,code;
	if(cmdline_lookup("blkdev_nvme_test")<0)return;
	completion_init(&start,"nvme-concurrent-start");
	for(unsigned index=0;index<2U;index++){
		tests[index].disk=blk_disk_get_by_name(index?"nvme0n64":"nvme0n63");
		tests[index].start=&start;
		if(!tests[index].disk||!tests[index].disk->identity||
			strcmp(tests[index].disk->identity->serial,"BLKDEV-ROUND4")){
			check(false,"find two disposable namespaces on the NVMe test controller");
			goto out;
		}
		workers[index]=task_create_kernel_ex("nvme-io-test",block_test_nvme_io,
			&tests[index],TASK_PRIORITY_DEFAULT,false);
		if(!workers[index]||task_start(workers[index])){
			check(false,"start concurrent I/O on the real NVMe namespaces");
			goto out;
		}
		launched++;
	}
	complete_all(&start);
	for(unsigned iteration=0;iteration<128U;iteration++){
		gendisk*disk=tests[iteration%2U].disk;
		memzero(&identity,sizeof(identity));
		r=nvme_namespace_read_identity(disk->private,&identify,&identity);
		if(r||strcmp(identity.designator,disk->identity->designator))identities=false;
		task_yield();
	}
	check(identities,"keep namespace UUIDs intact during concurrent descriptor DMA and I/O");
	invalid.controller=((nvme_namespace*)tests[0].disk->private)->controller;
	invalid.id=UINT32_MAX;
	memzero(&identity,sizeof(identity));
	r=nvme_namespace_read_identity(&invalid,&identify,&identity);
	check(r!=0&&!identity.designator[0],
		"do not parse descriptor DMA after an unsuccessful NVMe command");
out:
	complete_all(&start);
	for(unsigned index=0;index<launched;index++)
		check(task_join(workers[index],&code)==0&&!code,
			"preserve NVMe write and read data while namespace descriptors are read");
	for(unsigned index=0;index<2U;index++)
		if(tests[index].disk)blk_disk_put(tests[index].disk);
}

static void block_test_gpt_4096(void){
	const size_t block=4096U;
	const uint64_t disk_blocks=32U;
	uint8_t*mbr=zalloc(block),*header=zalloc(block),*entries=zalloc(block);
	gendisk*vendor=NULL;
	gendisk*d=NULL;
	int cleanup;
	int r;
	if(unlikely(!mbr||!header||!entries)){
		check(false,"allocate a 4096-byte-sector GPT fixture");
		goto out;
	}
	if((r=ramdisk_create("gpt-test",makedev(241,16),block*disk_blocks,&d))!=0){
		check(false,"create a 4096-byte-sector GPT disk");
		goto out;
	}
	d->logical_block_size=(unsigned)block;
	d->physical_block_size=(unsigned)block;
	mbr[446U+4U]=0xeeU;
	block_test_store_le32(mbr+446U+8U,1U);
	block_test_store_le32(mbr+446U+12U,(uint32_t)(disk_blocks-1U));
	mbr[510U]=0x55U,mbr[511U]=0xaaU;
	entries[0]=0x28U;
	entries[16U]=0x55U;
	block_test_store_le64(entries+32U,8U);
	block_test_store_le64(entries+40U,15U);
	entries[15U*128U]=0x29U;
	entries[15U*128U+16U]=0x56U;
	block_test_store_le64(entries+15U*128U+32U,16U);
	block_test_store_le64(entries+15U*128U+40U,23U);
	block_test_store_utf16_name(entries+15U*128U,"vendor_a");
	memcpy(header,"EFI PART",8U);
	block_test_store_le32(header+8U,0x00010000U);
	block_test_store_le32(header+12U,92U);
	block_test_store_le64(header+24U,1U);
	block_test_store_le64(header+32U,disk_blocks-1U);
	block_test_store_le64(header+40U,3U);
	block_test_store_le64(header+48U,disk_blocks-3U);
	header[56U]=0xa5U;
	block_test_store_le64(header+72U,2U);
	block_test_store_le32(header+80U,16U);
	block_test_store_le32(header+84U,128U);
	block_test_store_le32(header+88U,crc32(entries,16U*128U));
	block_test_store_le32(header+16U,crc32(header,92U));
	r=blk_write(d,0,mbr,block);
	if(!r)r=blk_write(d,block/BLOCK_SECTOR_SIZE,header,block);
	if(!r)r=blk_write(d,2U*block/BLOCK_SECTOR_SIZE,entries,block);
	if(!r)r=blk_parse_partitions(d);
	check(
		r==0&&d->partitions[0]&&d->partitions[0]->start_sector==8U*block/BLOCK_SECTOR_SIZE&&
		d->partitions[0]->capacity==8U*block/BLOCK_SECTOR_SIZE&&d->partitions[0]->logical_block_size==block,
		"parse GPT LBAs in 4096-byte logical sectors without exposing the protective MBR"
	);
	check(
		d->partitions[15]&&d->partitions[15]->start_sector==16U*block/BLOCK_SECTOR_SIZE&&
		d->partitions[15]->capacity==8U*block/BLOCK_SECTOR_SIZE&&
		major(d->partitions[15]->dev)==BLOCK_EXTENDED_MAJOR&&
		!strcmp(d->partitions[15]->part_label,"vendor_a"),
		"register GPT partition 16 with an extended device number and its PARTLABEL"
	);
	vendor=blk_disk_get_by_partlabel("vendor_a");
	check(
		vendor&&vendor==d->partitions[15]&&vendor->parent==d&&vendor->logical_block_size==block,
		"resolve GPT partition 16 through its PARTLABEL"
	);
	if(vendor)blk_disk_put(vendor),vendor=NULL;
	cleanup=del_disk(d);
	check(cleanup==0,"remove a GPT disk and its parsed partitions");
	out:
	free(entries);
	free(header);
	free(mbr);
}

static __attribute__((noinline)) bool block_test_readlink(
	const char*path,const char*target
){
	char buffer[FILE_PATH_MAX];
	size_t used=0;
	int r=devfs_readlink(path,buffer,sizeof(buffer),&used);
	if(r||used>=sizeof(buffer))return false;
	buffer[used]=0;
	if(!target)return true;
	return !strcmp(buffer,target);
}

static bool block_test_wait_link(const char*path,const char*target){
	selftest_wait_loop_state("block symlink matches target","path=%s target=%s matches=0",path,target){
		if(block_test_readlink(path,target))return true;
		task_msleep(50);
	}
}

static bool block_test_wait_missing(const char*path){
	char absolute[FILE_PATH_MAX];
	selftest_wait_loop_state("block node disappears","path=%s missing=0",path){
		file*fo=NULL;
		int r;
		if(path[0]=='/')strlcpy(absolute,path,sizeof(absolute));
		else snprintf(absolute,sizeof(absolute),"/dev/%s",path);
		r=file_open(NULL,&fo,absolute,FILE_READ|FILE_PATH|FILE_NOFOLLOW);
		if(fo)file_unref(fo);
		if(r==ENOENT)return true;
		task_msleep(50);
	}
}

typedef struct block_probe_test{
	gendisk disk;
	request_queue queue;
	completion entered,release,done;
	uint8_t data[4U*BLOCK_SECTOR_SIZE];
	bool hold,change;
	int removed;
}block_probe_test;

static int block_test_probe_submit(gendisk*disk,bio*b){
	block_probe_test*test=disk->private;
	size_t offset=(size_t)b->sector*BLOCK_SECTOR_SIZE;
	if(b->op!=BIO_READ)return EINVAL;
	if(test->hold){
		complete(&test->entered);
		while(wait_for_completion(&test->release))task_yield();
	}
	if(test->change&&b->sector==3U){
		test->change=false;
		blk_disk_notify_change(disk);
	}
	for(size_t index=0;index<b->vec_count;index++){
		size_t length=b->vecs[index].len;
		memzero(b->vecs[index].data,length);
		if(offset<sizeof(test->data))memcpy(b->vecs[index].data,
			test->data+offset,MIN(length,sizeof(test->data)-offset));
		offset+=length;
	}
	bio_endio(b,0);
	return 0;
}

static const block_device_operations block_test_probe_ops={
	.submit=block_test_probe_submit,
};

static int block_test_probe_remove(void*data){
	block_probe_test*test=data;
	test->removed=del_disk(&test->disk);
	complete(&test->done);
	return 0;
}

static void block_test_probe_lifetime(void){
	block_probe_test*test=zalloc(sizeof(*test));
	task*worker=NULL;
	bool started=false;
	int code;
	if(!test){
		check(false,"allocate a metadata probe lifetime fixture");
		return;
	}
	blk_queue_init(&test->queue);
	test->disk.queue=&test->queue;
	test->disk.ops=&block_test_probe_ops;
	test->disk.private=test;
	test->disk.capacity=64U;
	test->disk.no_partition_scan=true;
	test->disk.dev=makedev(243,0);
	strlcpy(test->disk.name,"link-probe",sizeof(test->disk.name));
	completion_init(&test->entered,"probe-entered");
	completion_init(&test->release,"probe-release");
	completion_init(&test->done,"probe-removed");
	test->hold=true;
	if(add_disk(&test->disk)){
		check(false,"publish a disk with a blocked metadata read");
		goto out;
	}
	if(selftest_wait_completion(&test->entered)){
		check(false,"observe the automatic metadata probe entering I/O");
		goto out;
	}
	worker=task_create_kernel_ex("probe-remove",block_test_probe_remove,test,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		check(false,"start disk removal during metadata I/O");
		goto out;
	}
	started=true;
	check(wait_for_completion_timeout(&test->done,30)==ETIMEDOUT,
		"disk removal waits for the active metadata probe");
	complete_all(&test->release);
	check(task_join(worker,&code)==0&&!code&&!test->removed,
		"drain the automatic reader before completing disk removal");
	started=false;
	check(!test->disk.registered&&!test->disk.registry_registered&&
		!test->disk.openers&&!test->disk.probe_users,
		"remove every published reference before releasing the disk backend");
out:
	complete_all(&test->release);
	if(started)task_join(worker,&code);
	if(test->disk.registry_registered&&del_disk(&test->disk))return;
	free(test);
}

static void block_test_fat_generation(void){
	block_probe_test*test=zalloc(sizeof(*test));
	fs_volume_metadata metadata;
	uint8_t*boot;
	if(!test){
		check(false,"allocate a FAT media-change fixture");
		return;
	}
	blk_queue_init(&test->queue);
	test->disk.queue=&test->queue;
	test->disk.ops=&block_test_probe_ops;
	test->disk.private=test;
	test->disk.capacity=128U;
	test->disk.no_partition_scan=true;
	test->disk.dev=makedev(243,16);
	strlcpy(test->disk.name,"link-media",sizeof(test->disk.name));
	boot=test->data;
	block_test_store_le16(boot+11U,512U);
	boot[13]=1U,boot[16]=2U,boot[38]=0x29U;
	block_test_store_le16(boot+14U,1U);
	block_test_store_le16(boot+17U,16U);
	block_test_store_le16(boot+19U,128U);
	block_test_store_le16(boot+22U,1U);
	boot[39]=0x12U,boot[510]=0x55U,boot[511]=0xaaU;
	memcpy(boot+3U*512U,"NEWLABEL   ",11U);
	boot[3U*512U+11U]=0x08U;
	if(add_disk(&test->disk)){
		check(false,"publish a FAT disk for media generation checks");
		goto out;
	}
	blk_disk_probe_stop(&test->disk);
	test->change=true;
	check(fat_probe_metadata(&test->disk,&metadata)==ESTALE&&
		!metadata.uuid[0]&&!metadata.label[0],
		"reject mixed FAT UUID and label when media changes during the root read");
out:
	if(test->disk.registry_registered&&del_disk(&test->disk))return;
	free(test);
}

static bool block_test_folder(const char*path){
	file*fo=NULL;
	int r=file_open(NULL,&fo,path,FILE_READ|FILE_DIR);
	bool ok=r==0&&fo&&fo->type==FILE_FOLDER;
	if(fo)file_unref(fo);
	return ok;
}

static int block_test_read(const char*path,char*buffer,size_t size){
	file*fo=NULL;
	size_t done=0;
	int r;
	if((r=file_open(NULL,&fo,path,FILE_READ))!=0)return r;
	r=file_read(fo,buffer,size-1U,&done);
	file_unref(fo);
	if(r)return r;
	buffer[done]=0;
	return 0;
}

static uint64_t block_test_diskseq(const char*name){
	char path[FILE_PATH_MAX],value[64];
	if(snprintf(path,sizeof(path),"/sys/block/%s/diskseq",name)<0)return 0;
	if(block_test_read(path,value,sizeof(value))!=0)return 0;
	return strtoull(value,NULL,10);
}

static uint64_t block_test_wait_diskseq(const char*name){
	selftest_wait_loop_state("block disk sequence becomes nonzero","name=%s diskseq=0",name){
		uint64_t value=block_test_diskseq(name);
		if(value)return value;
		task_msleep(50);
	}
}

static uint64_t block_test_ioctl_sequence(file*fo){
	const uintn_t address=0x13000000U;
	mm_struct*mm=mm_new();
	uint64_t sequence=0;
	intn_t result=-1;
	if(!mm)return 0;
	if(!mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
		!file_ioctl(fo,BLKGETDISKSEQ,address,mm,&result))
		(void)mm_copy_from_user(mm,&sequence,address,sizeof(sequence));
	mm_unref(mm);
	return sequence;
}

static __attribute__((noinline)) void block_test_media_sequence(void){
	gendisk*disk=NULL;
	file*whole=NULL,*partition=NULL,*attribute=NULL;
	blk_disk_record record;
	uint64_t before,after;
	char old_path[128],old_part[128],new_path[128],new_part[128],value[64];
	size_t done=0;
	if(ramdisk_create("link-media-seq",makedev(243,80),64U*BLOCK_SECTOR_SIZE,&disk)){
		check(false,"create a disk that retains its object across media changes");
		return;
	}
	if(blk_partition_add(disk,0,8U,8U,"seq-part",NULL)){
		check(false,"publish the media-sequence test partition");
		goto out;
	}
	before=block_test_wait_diskseq(disk->name);
	snprintf(old_path,sizeof(old_path),"disk/by-diskseq/%"FMT_U64,before);
	snprintf(old_part,sizeof(old_part),"%s-part1",old_path);
	check(before&&block_test_wait_link(old_path,"/dev/link-media-seq")&&
		block_test_wait_link(old_part,"/dev/link-media-seq1"),
		"publish diskseq links for the original disk and partition");
	if(file_open(NULL,&whole,"/dev/link-media-seq",FILE_READ)||
		file_open(NULL,&partition,"/dev/link-media-seq1",FILE_READ)||
		file_open(NULL,&attribute,"/sys/block/link-media-seq/diskseq",FILE_READ)){
		check(false,"retain the disk, partition and sysfs handles across media replacement");
		goto out;
	}
	check(block_test_ioctl_sequence(whole)==before&&block_test_ioctl_sequence(partition)==before,
		"return the same original diskseq through parent and partition ioctls");
	blk_disk_notify_policy_change(disk);
	check(blk_disk_sequence(disk)==before,"keep diskseq unchanged for a policy-only event");
	blk_disk_notify_change(disk);
	after=blk_disk_sequence(disk);
	snprintf(new_path,sizeof(new_path),"disk/by-diskseq/%"FMT_U64,after);
	snprintf(new_part,sizeof(new_part),"%s-part1",new_path);
	check(after>before&&block_test_wait_link(new_path,"/dev/link-media-seq")&&
		block_test_wait_link(new_part,"/dev/link-media-seq1"),
		"allocate and publish a new global diskseq after media replacement");
	check(block_test_wait_missing(old_path)&&block_test_wait_missing(old_part),
		"remove the old diskseq and partition aliases for the replaced medium");
	check(blk_disk_record_get(disk->partitions[0],&record)==0&&record.diskseq==after&&
		block_test_ioctl_sequence(whole)==after&&block_test_ioctl_sequence(partition)==after,
		"reject an old diskseq comparison on both retained file handles and registry snapshots");
	check(file_read(attribute,value,sizeof(value)-1U,&done)==0&&done<sizeof(value),
		"read the retained diskseq attribute after media replacement");
	if(done>=sizeof(value))done=0;
	value[done]=0;
	check(strtoull(value,NULL,10)==after,"update an already-open diskseq attribute to the new sequence");
out:
	if(attribute)file_unref(attribute);
	if(partition)file_unref(partition);
	if(whole)file_unref(whole);
	if(disk)check(del_disk(disk)==0,"remove the disk after media sequence validation");
}

static int block_test_fat_fixture(
	gendisk*d,uint64_t sector,const char*boot_label,const char*root_label,
	const uint8_t serial[4],uint8_t signature
){
	uint8_t boot[BLOCK_SECTOR_SIZE],root[BLOCK_SECTOR_SIZE];
	int r;
	memzero(boot,sizeof(boot));
	memzero(root,sizeof(root));
	block_test_store_le16(boot+11U,BLOCK_SECTOR_SIZE);
	boot[13U]=1U,boot[16U]=2U,boot[21U]=0xf8U;
	block_test_store_le16(boot+14U,1U);
	block_test_store_le16(boot+17U,16U);
	block_test_store_le16(boot+19U,128U);
	block_test_store_le16(boot+22U,1U);
	boot[38U]=signature;
	memcpy(boot+39U,serial,4U);
	if(boot_label){
		memset(boot+43U,' ',11U);
		memcpy(boot+43U,boot_label,MIN(strlen(boot_label),11U));
	}
	boot[510U]=0x55U,boot[511U]=0xaaU;
	if(root_label){
		memset(root,' ',11U);
		memcpy(root,root_label,MIN(strlen(root_label),11U));
		root[11U]=0x08U;
	}
	if((r=blk_write(d,sector,boot,sizeof(boot)))!=0)return r;
	return blk_write(d,sector+3U,root,sizeof(root));
}

static int block_test_ext_fixture(
	gendisk*d,uint64_t sector,const uint8_t uuid[16],const char*label
){
	uint8_t super[1024];
	memzero(super,sizeof(super));
	block_test_store_le16(super+56U,0xef53U);
	memcpy(super+104U,uuid,16U);
	strlcpy((char*)super+120U,label,16U);
	return blk_write(d,sector+2U,super,sizeof(super));
}

static void block_test_gpt_entry(
	uint8_t*entry,uint64_t first,uint64_t last,uint8_t seed,const char*name
){
	for(size_t i=0;i<16U;i++)entry[i]=(uint8_t)(0xa0U+i);
	for(size_t i=0;i<16U;i++)entry[16U+i]=(uint8_t)(seed+i);
	block_test_store_le64(entry+32U,first);
	block_test_store_le64(entry+40U,last);
	block_test_store_utf16_name(entry,name);
}

static int block_test_gpt_create(gendisk*d){
	const size_t sectors=64U,block=BLOCK_SECTOR_SIZE;
	uint8_t*mbr=zalloc(block),*header=zalloc(block),*entries=zalloc(4U*block);
	int r;
	if(!mbr||!header||!entries){
		r=ENOMEM;
		goto out;
	}
	mbr[446U+4U]=0xeeU;
	block_test_store_le32(mbr+446U+8U,1U);
	block_test_store_le32(mbr+446U+12U,(uint32_t)(sectors-1U));
	mbr[510U]=0x55U,mbr[511U]=0xaaU;
	block_test_gpt_entry(entries,8U,15U,1U,"boot_a");
	block_test_gpt_entry(entries+128U,20U,27U,0x11U,"system_a");
	memcpy(header,"EFI PART",8U);
	block_test_store_le32(header+8U,0x00010000U);
	block_test_store_le32(header+12U,92U);
	block_test_store_le64(header+24U,1U);
	block_test_store_le64(header+32U,sectors-1U);
	block_test_store_le64(header+40U,3U);
	block_test_store_le64(header+48U,sectors-3U);
	header[56U]=0xa5U;
	block_test_store_le64(header+72U,2U);
	block_test_store_le32(header+80U,16U);
	block_test_store_le32(header+84U,128U);
	block_test_store_le32(header+88U,crc32(entries,16U*128U));
	block_test_store_le32(header+16U,crc32(header,92U));
	if((r=blk_write(d,0,mbr,block))!=0)goto out;
	if((r=blk_write(d,1,header,block))!=0)goto out;
	if((r=blk_write(d,2,entries,4U*block))!=0)goto out;
	r=blk_parse_partitions(d);
	out:
	free(entries);
	free(header);
	free(mbr);
	return r;
}

static bool block_test_identity(
	gendisk*d,const char*bus,const char*serial,const char*path,
	const char*usb_vendor,const char*usb_product,const char*usb_serial,
	unsigned revision,const char*controller,unsigned target,unsigned lun,
	bool scsi
){
	blk_disk_identity*id=zalloc(sizeof(*id)),*old;
	if(!id)return false;
	strlcpy(id->bus,bus,sizeof(id->bus));
	strlcpy(id->serial,serial,sizeof(id->serial));
	strlcpy(id->path,path,sizeof(id->path));
	strlcpy(id->usb_vendor,usb_vendor,sizeof(id->usb_vendor));
	strlcpy(id->usb_product,usb_product,sizeof(id->usb_product));
	strlcpy(id->usb_serial,usb_serial,sizeof(id->usb_serial));
	strlcpy(id->controller,controller,sizeof(id->controller));
	id->scsi_target=target,id->scsi_lun=lun,id->scsi_valid=scsi;
	id->usb_revision=(uint8_t)revision;
	spinlock_lock(&d->lifetime_lock);
	old=d->identity,d->identity=id;
	spinlock_unlock(&d->lifetime_lock);
	free(old);
	blk_disk_notify_policy_change(d);
	return true;
}

static __attribute__((noinline)) void block_test_boot_select(void){
	gendisk*early=NULL,*boot=NULL;
	char*saved=NULL;
	size_t length=cmdline_get_length();
	int r;
	if(!(saved=malloc(length+1U)))return;
	cmdline_copy(saved,length+1U);
	if((r=ramdisk_create("link-boot-early",makedev(242,48),
		16U*BLOCK_SECTOR_SIZE,&early))!=0){
		check(false,"create an early non-boot disk");
		goto out;
	}
	cmdline_set("block-link-boot-test=1",0);
	check(block_test_identity(early,"virtio","EARLY","pci-0000:00:09.0",
		NULL,NULL,NULL,0,"usb/early",0,0,false),
		"publish an earlier non-boot controller");
	check(block_test_wait_missing("block/bootdevice"),
		"do not guess a boot device without boot information");
	cmdline_set("androidboot.boot_devices=/dev/block/platform/soc/later/by-name",0);
	check(block_test_wait_missing("block/bootdevice"),
		"wait for the configured boot controller instead of using an earlier disk");
	if((r=ramdisk_create("link-boot",makedev(242,64),
		64U*BLOCK_SECTOR_SIZE,&boot))!=0){
		check(false,"create the configured boot disk");
		goto out;
	}
	check(block_test_identity(boot,"scsi","BOOT","pci-0000:00:0a.0",
		NULL,NULL,NULL,0,"soc/later",0,0,true),
		"publish the configured boot controller");
	check(blk_partition_add(boot,0,8,8,"boot_a",NULL)==0,
		"add a boot controller partition");
	check(block_test_wait_link("block/bootdevice","/dev/block/platform/soc/later"),
		"select the configured boot controller, not the earliest disk");
	check(block_test_wait_link("block/by-name","/dev/block/platform/soc/later/by-name"),
		"point Android by-name at the configured boot controller");
	check(block_test_wait_link("block/platform/soc/later/by-name/boot_a","/dev/link-boot1"),
		"create Android by-name links below the configured controller");
	check(del_disk(boot)==0,"remove the configured boot disk");
	boot=NULL;
	check(block_test_wait_missing("block/bootdevice"),
		"remove boot aliases when the configured controller goes away");
	check(block_test_wait_missing("block/by-name"),
		"do not leave Android by-name on an earlier non-boot disk");
	out:
	if(boot)del_disk(boot);
	if(early)del_disk(early);
	cmdline_set(saved,0);
	free(saved);
}

static __attribute__((noinline)) void block_test_boot_linux_name(void){
	gendisk*boot=NULL,*lun=NULL,*conflict=NULL;
	char*saved=NULL;
	size_t length=cmdline_get_length();
	int r;
	if(!(saved=malloc(length+1U)))return;
	cmdline_copy(saved,length+1U);
	cmdline_set(
		"androidboot.bootdevice=1d84000.ufshc "
		"androidboot.boot_devices=soc/1d84000.ufshc",0
	);
	if((r=ramdisk_create("link-ufs",makedev(242,80),
		64U*BLOCK_SECTOR_SIZE,&boot))!=0){
		check(false,"create a Linux-named UFS boot disk");
		goto out;
	}
	check(block_test_identity(boot,"scsi","UFS",
		"platform-1d84000.ufshc-scsi-0:0:0:0",
		NULL,NULL,NULL,0,"soc/1d84000.ufshc",0,0,true),
		"publish a Linux-named UFS controller");
	check(blk_partition_add(boot,0,8,8,"boot_a",NULL)==0,
		"add a UFS boot partition");
	check(block_test_wait_link("block/bootdevice",
		"/dev/block/platform/soc/1d84000.ufshc"),
		"select the controller from androidboot.boot_devices");
	check(block_test_wait_link("block/by-name",
		"/dev/block/platform/soc/1d84000.ufshc/by-name"),
		"point Android by-name at the Linux-named controller");
	check(block_test_wait_link(
		"block/platform/soc/1d84000.ufshc/by-name/boot_a","/dev/link-ufs1"),
		"create Android by-name links below the Linux platform path");
	check(block_test_wait_link(
		"disk/by-path/platform-1d84000.ufshc-scsi-0:0:0:0","/dev/link-ufs"),
		"use the Linux platform name in udev by-path");
	check(block_test_wait_link(
		"disk/by-path/platform-1d84000.ufshc-scsi-0:0:0:0-part1",
		"/dev/link-ufs1"),
		"use the Linux platform name in udev partition by-path");
	if(ramdisk_create("link-ufs-lun",makedev(242,128),
		64U*BLOCK_SECTOR_SIZE,&lun))goto out;
	check(block_test_identity(lun,"scsi","UFS-LUN",
		"platform-1d84000.ufshc-scsi-0:0:0:1",
		NULL,NULL,NULL,0,"soc/1d84000.ufshc",0,1,true),
		"publish a second LUN on the same boot controller");
	cmdline_set("androidboot.bootdevice=missing",0);
	blk_disk_notify_policy_change(lun);
	check(block_test_wait_missing("block/bootdevice"),
		"clear aliases before testing the basename parameter alone");
	cmdline_set("androidboot.bootdevice=1d84000.ufshc",0);
	blk_disk_notify_policy_change(lun);
	check(block_test_wait_link("block/bootdevice",
		"/dev/block/platform/soc/1d84000.ufshc"),
		"bootdevice alone accepts multiple LUNs on one controller");
	if(ramdisk_create("link-ufs-conflict",makedev(242,144),
		64U*BLOCK_SECTOR_SIZE,&conflict))goto out;
	check(block_test_identity(conflict,"scsi","UFS-CONFLICT","",
		NULL,NULL,NULL,0,"other/1d84000.ufshc",0,0,true),
		"publish another controller with the same basename");
	check(block_test_wait_missing("block/bootdevice"),
		"reject the same basename on different full controller paths");
	check(block_test_wait_missing("block/by-name"),
		"remove Android by-name when the boot controller is ambiguous");
	cmdline_set("androidboot.boot_devices=soc/1d84000.ufshc",0);
	blk_disk_notify_policy_change(lun);
	check(block_test_wait_link("block/bootdevice",
		"/dev/block/platform/soc/1d84000.ufshc"),
		"boot_devices alone selects the full controller path with multiple LUNs");
	check(del_disk(conflict)==0,"remove the conflicting controller");
	conflict=NULL;
	cmdline_set("androidboot.bootdevice=1d84000.ufshc",0);
	check(del_disk(boot)==0,"remove the Linux-named UFS disk");
	boot=NULL;
	check(block_test_wait_link("block/bootdevice",
		"/dev/block/platform/soc/1d84000.ufshc"),
		"retain bootdevice while another LUN still belongs to its controller");
	check(del_disk(lun)==0,"remove the last LUN on the boot controller");
	lun=NULL;
	check(block_test_wait_missing("block/bootdevice"),
		"remove boot aliases with the Linux-named disk");
	out:
	if(conflict)del_disk(conflict);
	if(lun)del_disk(lun);
	if(boot)del_disk(boot);
	cmdline_set(saved,0);
	free(saved);
}

static __attribute__((noinline)) void block_test_boot_fallback(void){
	void*tree=NULL,*saved_fdt=fdt_address;
	gendisk*other=NULL,*boot=NULL;
	blk_boot_partition hint;
	blk_partition_info info;
	struct{
		harddrive_device_path hd;
		efi_device_path_protocol end;
	}path={
		.hd={
			.header={MEDIA_DEVICE_PATH,MEDIA_HARDDRIVE_DP,sizeof(path.hd)},
			.part_number=1U,.part_start=8U,.part_size=8U,
			.mbr_type=MBR_TYPE_EFI_PARTITION_TABLE_HEADER,
			.signature_type=SIGNATURE_TYPE_GUID,
		},
		.end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(path.end)},
	};
	char*saved=NULL;
	size_t length=cmdline_get_length();
	int chosen,r;
	if(!(saved=malloc(length+1U)))return;
	cmdline_copy(saved,length+1U);
	cmdline_set("block-link-fallback-test=1",0);
	for(size_t index=0;index<sizeof(path.hd.signature);index++)
		path.hd.signature[index]=(uint8_t)(0xa0U+index);
	if(!uefi_loader_parse_boot_path(&path.hd.header,&hint)){
		check(false,"parse the loaded image hard-drive device path");
		goto out;
	}
	check(hint.scheme==BLK_PARTITION_GPT&&hint.start_lba==8U&&
		hint.size_lba==8U&&hint.signature_type==BLK_BOOT_SIGNATURE_GUID&&
		!memcmp(hint.signature,path.hd.signature,sizeof(hint.signature)),
		"preserve the unique partition GUID from the EFI HD signature");
	if(!(tree=malloc(4096))||fdt_create_empty_tree(tree,4096)||
		(chosen=fdt_add_subnode(tree,0,"chosen"))<0||
		fdt_setprop(tree,chosen,BLK_BOOT_PARTITION_PROP,
		&hint,sizeof(hint))){
		check(false,"build a boot partition hint");
		goto out;
	}
	fdt_address=tree;
	if((r=ramdisk_create("link-fallback-other",makedev(242,96),
		64U*BLOCK_SECTOR_SIZE,&other))!=0){
		check(false,"create a disk with a different boot signature");
		goto out;
	}
	check(block_test_identity(other,"scsi","OTHER",
		"platform-soc_other-scsi-0:0:0:0",
		NULL,NULL,NULL,0,"soc/other",0,0,true),
		"publish a non-boot controller");
	memzero(&info,sizeof(info));
	info.scheme=BLK_PARTITION_GPT;
	info.number=1U;
	info.start_lba=info.size_lba=8U;
	check(blk_partition_add(other,0,8,8,"boot_a",&info)==0,
		"add an unrelated partition with the same geometry");
	if((r=ramdisk_create("link-fallback-boot",makedev(242,112),
		64U*BLOCK_SECTOR_SIZE,&boot))!=0){
		check(false,"create the disk named by the boot partition hint");
		goto out;
	}
	check(block_test_identity(boot,"scsi","FALLBACK",
		"platform-soc_boot-scsi-0:0:0:0",
		NULL,NULL,NULL,0,"soc/boot",0,0,true),
		"publish the controller holding the running boot partition");
	spinlock_lock(&boot->lifetime_lock);
	memzero(&boot->partition,sizeof(boot->partition));
	boot->partition.scheme=BLK_PARTITION_GPT;
	boot->partition.size_lba=64U;
	memcpy(boot->partition.disk_guid,hint.signature,sizeof(hint.signature));
	spinlock_unlock(&boot->lifetime_lock);
	blk_disk_notify_policy_change(boot);
	info.number=1U;
	memcpy(info.unique_guid,hint.signature,sizeof(info.unique_guid));
	check(blk_partition_add(boot,0,8,8,"boot_a",&info)==0,
		"add the partition named by the boot partition hint");
	check(block_test_wait_link("block/bootdevice",
		"/dev/block/platform/soc/boot"),
		"select the boot device from the running boot partition");
	check(block_test_wait_link("block/by-name",
		"/dev/block/platform/soc/boot/by-name"),
		"point Android by-name at the running boot partition");
	check(block_test_wait_link(
		"block/platform/soc/boot/by-name/boot_a","/dev/link-fallback-boot1"),
		"create by-name links for the running boot partition");
	spinlock_lock(&boot->partitions[0]->lifetime_lock);
	memzero(boot->partitions[0]->partition.unique_guid,sizeof(info.unique_guid));
	spinlock_unlock(&boot->partitions[0]->lifetime_lock);
	blk_disk_notify_policy_change(boot->partitions[0]);
	check(block_test_wait_missing("block/bootdevice"),
		"a parent disk GUID cannot substitute for the EFI partition signature");
	spinlock_lock(&boot->partitions[0]->lifetime_lock);
	boot->partitions[0]->partition=info;
	spinlock_unlock(&boot->partitions[0]->lifetime_lock);
	blk_disk_notify_policy_change(boot->partitions[0]);
	check(block_test_wait_link("block/bootdevice","/dev/block/platform/soc/boot"),
		"restore aliases only after the partition GUID matches the EFI signature");
	spinlock_lock(&other->partitions[0]->lifetime_lock);
	other->partitions[0]->partition=info;
	spinlock_unlock(&other->partitions[0]->lifetime_lock);
	blk_disk_notify_policy_change(other->partitions[0]);
	check(block_test_wait_missing("block/bootdevice"),
		"reject cloned partition GUIDs on different controllers");
	check(block_test_wait_missing("block/by-name"),
		"remove Android by-name instead of selecting an arbitrary cloned disk");
	spinlock_lock(&other->partitions[0]->lifetime_lock);
	memzero(other->partitions[0]->partition.unique_guid,sizeof(info.unique_guid));
	spinlock_unlock(&other->partitions[0]->lifetime_lock);
	blk_disk_notify_policy_change(other->partitions[0]);
	check(block_test_wait_link("block/bootdevice","/dev/block/platform/soc/boot"),
		"restore the uniquely identified boot controller after the conflict clears");
	check(del_disk(boot)==0,"remove the disk holding the running boot partition");
	boot=NULL;
	check(block_test_wait_missing("block/bootdevice"),
		"do not fall back to a partition with a different disk signature");
	info.scheme=BLK_PARTITION_ELTORITO;
	memzero(&hint,sizeof(hint));
	hint.scheme=BLK_PARTITION_ELTORITO;
	hint.start_lba=hint.size_lba=8U;
	check(fdt_setprop(tree,chosen,BLK_BOOT_PARTITION_PROP,&hint,sizeof(hint))==0,
		"publish an unsigned optical boot partition hint");
	spinlock_lock(&other->partitions[0]->lifetime_lock);
	other->partitions[0]->partition=info;
	spinlock_unlock(&other->partitions[0]->lifetime_lock);
	blk_disk_notify_policy_change(other->partitions[0]);
	check(block_test_wait_link("block/bootdevice","/dev/block/platform/soc/other"),
		"accept a unique unsigned optical boot candidate");
	if(ramdisk_create("link-optical-copy",makedev(242,160),
		64U*BLOCK_SECTOR_SIZE,&boot))goto out;
	check(block_test_identity(boot,"scsi","OPTICAL-COPY","",
		NULL,NULL,NULL,0,"soc/optical-copy",0,0,true),
		"publish a second controller holding the same optical image");
	check(blk_partition_add(boot,0,8,8,"boot_a",&info)==0,
		"publish identical unsigned optical partition geometry");
	check(block_test_wait_missing("block/bootdevice"),
		"reject multiple unsigned optical candidates on different controllers");
	check(del_disk(boot)==0,"remove the duplicate optical controller");
	boot=NULL;
	check(block_test_wait_link("block/bootdevice","/dev/block/platform/soc/other"),
		"reconcile optical aliases after removing a conflicting controller");
	out:
	if(boot)del_disk(boot);
	if(other)del_disk(other);
	fdt_address=saved_fdt;
	free(tree);
	cmdline_set(saved,0);
	free(saved);
}

static size_t block_test_links_to(const char*dir,const char*target){
	file*fo=NULL;
	char absolute[FILE_PATH_MAX],path[FILE_PATH_MAX];
	char name[FILE_NAME_MAX],value[FILE_PATH_MAX];
	size_t used=0,count=0;
	if(snprintf(absolute,sizeof(absolute),"/dev/%s",dir)<0)return 0;
	if(file_open(NULL,&fo,absolute,FILE_READ|FILE_DIR)!=0)return 0;
	for(size_t i=0;i<4096U;i++){
		if(file_readdir(fo,i,name,sizeof(name))!=0)break;
		if(!name[0]||name[0]=='.')continue;
		if(snprintf(path,sizeof(path),"%s/%s",dir,name)<0)break;
		if(devfs_readlink(path,value,sizeof(value),&used)!=0)continue;
		if(used>=sizeof(value))continue;
		value[used]=0;
		if(!strcmp(value,target))count++;
	}
	file_unref(fo);
	return count;
}

static __attribute__((noinline)) void block_test_existing(void){
	blk_disk_record*records=NULL;
	size_t written=0,total=0;
	if(blk_registry_snapshot(NULL,0,&written,&total)!=0||!total)return;
	if(!(records=calloc(total,sizeof(*records))))return;
	if(blk_registry_snapshot(records,total,&written,&total)!=0)goto out;
	for(size_t i=0;i<written;i++){
		blk_disk_record*record=&records[i];
		char target[FILE_PATH_MAX],path[FILE_PATH_MAX];
		bool virtio,usb;
		if(record->parent_id)continue;
		if(snprintf(target,sizeof(target),"/dev/%s",record->name)<0)continue;
		snprintf(path,sizeof(path),"block/%s",record->name);
		check(block_test_wait_link(path,target),"link every existing Android block device");
		if(snprintf(path,sizeof(path),"disk/by-diskseq/%"FMT_U64,
			record->diskseq)<0)continue;
		check(block_test_wait_link(path,target),"link every existing disk by diskseq");
		virtio=!strcmp(record->identity.bus,"virtio")&&record->identity.serial[0];
		usb=record->identity.usb_serial[0]||record->identity.usb_product[0];
		if(virtio||usb)
			check(block_test_links_to("disk/by-id",target)>0,
				"give existing virtio and USB disks a by-id link");
		if(record->identity.path[0])
			check(block_test_links_to("disk/by-path",target)>0,
				"give existing disks a by-path link");
	}
	out:
	free(records);
}

static __attribute__((noinline)) void block_test_links(void){
	static const uint8_t serial_a[4]={1U,2U,3U,4U};
	static const uint8_t serial_b[4]={5U,6U,7U,8U};
	static const uint8_t serial_gpt[4]={0xcdU,0xabU,0x34U,0x12U};
	static const uint8_t ext_uuid[16]={
		0x12U,0x34U,0x56U,0x78U,0x9aU,0xbcU,0xdeU,0xf0U,
		0x11U,0x22U,0x33U,0x44U,0x55U,0x66U,0x77U,0x88U,
	};
	gendisk*gpt=NULL,*dup_a=NULL,*dup_b=NULL,*dup_c=NULL;
	file*diskseq_pin=NULL;
	uint64_t seq=0;
	size_t copied=0;
	uint8_t verify[BLOCK_SECTOR_SIZE];
	char path[FILE_PATH_MAX];
	int r;
	block_test_existing();
	if((r=ramdisk_create("link-gpt",makedev(242,0),64U*BLOCK_SECTOR_SIZE,&gpt))!=0){
		check(false,"create a disk for persistent link tests");
		goto out;
	}
	check(block_test_identity(gpt,"virtio","TESTSERIAL","pci-0000:00:08.0",
		NULL,NULL,NULL,0,"virtual/link-gpt",0,0,false),"publish a virtio disk identity");
	if((r=block_test_gpt_create(gpt))!=0){
		check(false,"create a GPT fixture for link tests");
		goto out;
	}
	check(
		gpt->partitions[0]&&gpt->partitions[1]&&
		!strcmp(gpt->partitions[0]->part_label,"boot_a")&&
		!strcmp(gpt->partitions[1]->part_label,"system_a"),
		"parse the two GPT partitions used by the link tests"
	);
	check(
		block_test_fat_fixture(gpt->partitions[0],0,"BOOTFS","bootfs",serial_gpt,0x29U)==0,
		"write a FAT volume with a root volume label"
	);
	check(
		blk_read(gpt->partitions[0],0,verify,sizeof(verify))==0&&
		verify[16U]==2U&&verify[510U]==0x55U,
		"read back the FAT volume written to the GPT partition"
	);
	check(
		block_test_ext_fixture(gpt->partitions[1],0,ext_uuid,"systemfs")==0,
		"write an ext volume for UUID links"
	);
	gendisk*held=blk_disk_get_by_id(gpt->registry_id);
	check(held&&del_disk(gpt)==EBUSY,"retain a disk with a normal reader during removal");
	if(held)blk_disk_put(held);
	blk_disk_notify_change(gpt);
	if(!(seq=blk_disk_sequence(gpt))){
		check(false,"expose /sys/block/link-gpt/diskseq");
		goto out;
	}
	check(block_test_wait_link("block/link-gpt","/dev/link-gpt"),
		"link an Android block node");
	check(block_test_wait_link("block/link-gpt1","/dev/link-gpt1"),
		"link an Android partition node");
	check(block_test_wait_link(
		"block/platform/virtual/link-gpt/by-name/boot_a","/dev/link-gpt1"),
		"link an Android controller by-name partition");
	check(block_test_folder("/dev/block/platform/virtual/link-gpt/by-name"),
		"create the Android controller by-name folder");
	check(block_test_wait_link(
		"disk/by-id/virtio-TESTSERIAL","/dev/link-gpt"),
		"create the udev virtio by-id link");
	check(block_test_wait_link(
		"disk/by-id/virtio-TESTSERIAL-part1","/dev/link-gpt1"),
		"create the udev virtio partition by-id link");
	check(block_test_wait_link(
		"disk/by-path/pci-0000:00:08.0","/dev/link-gpt"),
		"create the udev by-path link");
	check(block_test_wait_link(
		"disk/by-path/pci-0000:00:08.0-part2","/dev/link-gpt2"),
		"create the udev partition by-path link");
	check(block_test_wait_link(
		"disk/by-partlabel/boot_a","/dev/link-gpt1"),
		"create the udev PARTLABEL link");
	check(block_test_wait_link(
		"disk/by-partuuid/04030201-0605-0807-090a-0b0c0d0e0f10","/dev/link-gpt1"),
		"create the udev PARTUUID link");
	check(block_test_wait_link(
		"disk/by-partuuid/14131211-1615-1817-191a-1b1c1d1e1f20","/dev/link-gpt2"),
		"create the second udev PARTUUID link");
	check(block_test_wait_link("disk/by-label/bootfs","/dev/link-gpt1"),
		"prefer the FAT root label over the boot label");
	check(block_test_wait_missing("disk/by-label/BOOTFS"),
		"do not create a FAT boot label link when a root label exists");
	check(block_test_wait_link("disk/by-uuid/1234-ABCD","/dev/link-gpt1"),
		"create the FAT UUID link without a partition suffix");
	check(block_test_wait_link(
		"disk/by-uuid/12345678-9abc-def0-1122-334455667788","/dev/link-gpt2"),
		"create the ext UUID link without a partition suffix");
	check(block_test_wait_link("disk/by-label/systemfs","/dev/link-gpt2"),
		"create the ext label link");
	if(snprintf(path,sizeof(path),"disk/by-diskseq/%"FMT_U64,seq)<0)goto out;
	check(block_test_wait_link(path,"/dev/link-gpt"),
		"create the udev by-diskseq link");
	if(snprintf(path,sizeof(path),"disk/by-diskseq/%"FMT_U64"-part1",seq)<0)goto out;
	check(block_test_wait_link(path,"/dev/link-gpt1"),
		"create the udev partition by-diskseq link");
	block_test_boot_select();
	block_test_boot_linux_name();
	block_test_boot_fallback();
	if((r=ramdisk_create("link-dup-a",makedev(242,16),16U*BLOCK_SECTOR_SIZE,&dup_a))!=0){
		check(false,"create the first duplicate-label disk");
		goto out;
	}
	if((r=ramdisk_create("link-dup-b",makedev(242,32),16U*BLOCK_SECTOR_SIZE,&dup_b))!=0){
		check(false,"create the second duplicate-label disk");
		goto out;
	}
	check(block_test_identity(dup_b,"scsi","","pci-0000:00:14.0-usb-0:2:1.0-scsi-0:0:0:0",
		"abcd","1234","SERIAL",2U,"",0,0,true),"publish a USB disk identity");
	if((r=ramdisk_create("link-dup-c",makedev(242,40),16U*BLOCK_SECTOR_SIZE,&dup_c))!=0){
		check(false,"create the second USB LUN disk");
		goto out;
	}
	check(block_test_identity(dup_c,"scsi","","pci-0000:00:14.0-usb-0:2:1.0-scsi-0:0:1:0",
		"abcd","1234","SERIAL",2U,"",0,1,true),"publish a second USB LUN identity");
	check(block_test_fat_fixture(dup_a,0,NULL,"DUPLABEL",serial_a,0x28U)==0,
		"write the first duplicate-label FAT volume");
	check(
		blk_read(dup_a,0,verify,sizeof(verify))==0&&
		verify[16U]==2U&&verify[510U]==0x55U,
		"read back the first duplicate-label FAT volume"
	);
	check(block_test_fat_fixture(dup_b,0,"BOOTB","DUPLABEL",serial_b,0x29U)==0,
		"write the second duplicate-label FAT volume");
	blk_disk_notify_change(dup_a);
	blk_disk_notify_change(dup_b);
	check(block_test_wait_link("disk/by-label/DUPLABEL","/dev/link-dup-b"),
		"resolve a label collision to the newest disk");
	check(block_test_wait_missing("disk/by-label/BOOTB"),
		"prefer the root label in a FAT volume with both labels");
	check(block_test_wait_link("disk/by-uuid/0403-0201","/dev/link-dup-a"),
		"read a FAT serial from a 0x28 extended boot signature");
	check(block_test_folder("/dev/block/platform/virtual/link-dup-a/by-name"),
		"create an Android by-name folder for a disk without partitions");
	check(block_test_wait_link("disk/by-id/usb-abcd_1234_SERIAL-0:0","/dev/link-dup-b"),
		"create the udev USB by-id link with target and LUN");
	check(block_test_wait_link("disk/by-id/usb-abcd_1234_SERIAL-0:1","/dev/link-dup-c"),
		"keep the second USB LUN by-id link distinct");
	check(block_test_wait_link(
		"disk/by-path/pci-0000:00:14.0-usb-0:2:1.0-scsi-0:0:0:0","/dev/link-dup-b"),
		"create the udev USB by-path link");
	check(block_test_wait_link(
		"disk/by-path/pci-0000:00:14.0-usbv2-0:2:1.0-scsi-0:0:0:0","/dev/link-dup-b"),
		"create the udev USB revision by-path link");
	check(del_disk(dup_c)==0,"remove the second USB LUN disk");
	dup_c=NULL;
	check(block_test_wait_missing("disk/by-id/usb-abcd_1234_SERIAL-0:1"),
		"remove only the second USB LUN by-id link");
	check(del_disk(dup_b)==0,"remove the newest duplicate-label disk");
	dup_b=NULL;
	check(block_test_wait_link("disk/by-label/DUPLABEL","/dev/link-dup-a"),
		"promote the older disk after removing the label collision winner");
	check(block_test_wait_missing("disk/by-id/usb-abcd_1234_SERIAL-0:0"),
		"remove USB links when the disk goes away");
	check(del_disk(dup_a)==0,"remove the older duplicate-label disk");
	dup_a=NULL;
	check(block_test_wait_missing("disk/by-label/DUPLABEL"),
		"remove the last duplicate-label link");
	check(block_test_wait_missing("disk/by-uuid/0403-0201"),
		"remove FAT UUID links when the disk goes away");
	check(block_test_wait_missing("block/link-dup-a"),
		"remove Android block links when the disk goes away");
	check(file_open(NULL,&diskseq_pin,"/sys/block/link-gpt/diskseq",FILE_READ)==0&&
		diskseq_pin,"keep the GPT diskseq attribute open across unplug");
	check(del_disk(gpt)==0,"remove the GPT link-test disk");
	gpt=NULL;
	check(block_test_wait_missing("block/link-gpt"),"remove the Android GPT disk link");
	check(block_test_wait_missing("block/platform/virtual/link-gpt/by-name/boot_a"),
		"remove Android controller by-name links on unplug");
	check(block_test_wait_missing("disk/by-partlabel/boot_a"),
		"remove udev PARTLABEL links on unplug");
	check(block_test_wait_missing("disk/by-label/systemfs"),
		"remove filesystem links on unplug");
	check(diskseq_pin&&block_test_wait_missing("/sys/block/link-gpt/diskseq"),
		"retire a pinned diskseq attribute without blocking link removal");
	check(file_read(diskseq_pin,verify,1,&copied)==ENODEV&&!copied,
		"fence the retired diskseq attribute on its retained file");
	if(diskseq_pin)file_unref(diskseq_pin),diskseq_pin=NULL;
	check(block_test_wait_missing("/sys/block/link-gpt/diskseq"),
		"keep the retired diskseq path absent after its last reader closes");
	out:
	if(diskseq_pin)file_unref(diskseq_pin);
	if(dup_b)del_disk(dup_b);
	if(dup_c)del_disk(dup_c);
	if(dup_a)del_disk(dup_a);
	if(gpt)del_disk(gpt);
}

static bool block_test_property_bool(
	const char*path,const char*name,bool*value
){
	uint64_t raw[8];
	size_t len=0;
	if(ipcbus_kproperty_get(path,name,raw,sizeof(raw),&len,NULL))return false;
	return ipcbus_view_bool(ipcbus_view_root(raw,len,NULL),value);
}

static int block_test_property_set_bool(
	const char*path,const char*name,bool value
){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int32_t status=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_bool(&w,value);
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_write(path,name,data,len,0,&status);
	ipcbus_writer_fini(&w);
	if(!r&&status<0)r=-status;
	return r;
}

static void block_test_mounted_raw_write_guard(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	file*folder=NULL,*raw=NULL;
	uint8_t data[BLOCK_SECTOR_SIZE];
	bool allowed=true,disk_added=false,mounted=false;
	size_t done=0;
	int r=ENOMEM;
	if(!td){
		check(false,"allocate the mounted raw-write fixture");
		return;
	}
	memset(data,0xa5,sizeof(data));
	if((r=fat_test_disk_init(td,FAT_KIND_12)))goto out;
	td->disk.registered=false;
	strlcpy(td->disk.name,"raw-write-guard",sizeof(td->disk.name));
	td->disk.dev=makedev(246,8);
	if((r=add_disk(&td->disk)))goto out;
	disk_added=true;
	if((r=file_mkdir(filesystem_get_root(),&folder,"raw-write-guard-mnt",0755)))goto out;
	if((r=filesystem_mount(folder,"fat","raw-write-guard",&td->disk,NULL)))goto out;
	mounted=true;
	check(block_test_property_bool("/kernel/block",
		"AllowRawWriteWhileMounted",&allowed)&&!allowed,
		"publish the mounted raw-write switch disabled by default");
	check(!file_open(NULL,&raw,"/dev/raw-write-guard",FILE_WRITE)&&raw,
		"open a mounted block device for a raw write");
	if(raw)check(file_write(raw,data,sizeof(data),&done)==EBUSY&&!done,
		"reject a raw write while the filesystem owns its range");
	if(raw)file_unref(raw),raw=NULL;
	check(!block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",true),
		"allow raw writes to mounted block devices through ipcbus");
	check(block_test_property_bool("/kernel/block",
		"AllowRawWriteWhileMounted",&allowed)&&allowed,
		"the raw-write switch reports its enabled state");
	if(!file_open(NULL,&raw,"/dev/raw-write-guard",FILE_WRITE)&&raw){
		done=0;
		check(!file_set_pos(raw,(off_t)(td->disk.capacity-1U)*BLOCK_SECTOR_SIZE)&&
			!file_write(raw,data,sizeof(data),&done)&&done==sizeof(data),
			"write raw sectors after the switch allows a mounted device");
		file_unref(raw),raw=NULL;
	}else check(false,"reopen a mounted block device after the switch");
	td->disk.read_only=true;
	td->disk.erase_read_only=false;
	check(blk_write_protected_range(&td->disk,td->disk.capacity-1U,1),
		"protect read-only media without erase access from raw writes");
	check(file_open(NULL,&raw,"/dev/raw-write-guard",FILE_WRITE)==EROFS&&!raw,
		"the raw-write switch never overrides read-only media");
	if(raw)file_unref(raw),raw=NULL;
	td->disk.read_only=false;
	check(!block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",false),
		"restore the mounted raw-write switch default");
	if(!file_open(NULL,&raw,"/dev/raw-write-guard",FILE_WRITE)&&raw){
		done=0;
		check(file_write(raw,data,sizeof(data),&done)==EBUSY&&!done,
			"reject raw writes again after disabling the switch");
		file_unref(raw),raw=NULL;
	}else check(false,"reopen a mounted block device after disabling the switch");
	check(!filesystem_umount(folder),"unmount the raw-write guard fixture");
	mounted=false;
	file_unref(folder),folder=NULL;
	if(!file_open(NULL,&raw,"/dev/raw-write-guard",FILE_WRITE)&&raw){
		int write_result;
		done=0;
		write_result=file_set_pos(raw,(off_t)(td->disk.capacity-1U)*BLOCK_SECTOR_SIZE);
		if(!write_result)write_result=file_write(raw,data,sizeof(data),&done);
		if(write_result||done!=sizeof(data))
			log_error("unmounted raw write result=%d done=%zu",write_result,done);
		check(!write_result&&done==sizeof(data),
			"write raw sectors after the filesystem releases its range");
		file_unref(raw),raw=NULL;
	}else check(false,"reopen an unmounted block device for writing");
	out:
	if(raw)file_unref(raw);
	if(mounted)filesystem_umount(folder);
	if(folder)file_unref(folder);
	if(disk_added)del_disk(&td->disk);
	if(td)fat_test_disk_destroy(td);
	free(td);
	if(r)check(false,"complete the mounted raw-write lifecycle");
}

static void block_test_mounted_raw_claim_guard(void){
	gendisk*disk=NULL;
	uint8_t data[BLOCK_SECTOR_SIZE]={0};
	unsigned char claim=0,raw=0,other=0;
	bool claimed=false,raw_started=false,switch_enabled=false;
	int r=ramdisk_create("raw-claim-guard",makedev(246,11),
		4U*BLOCK_SECTOR_SIZE,&disk);
	check(!r&&disk,"create the mounted raw-claim fixture");
	if(r||!disk)return;
	r=blk_claim(disk,&claim);
	check(!r,"acquire an exclusive claim for the raw-write fixture");
	claimed=!r;
	if(claimed){
		r=block_test_property_set_bool("/kernel/block",
			"AllowRawWriteWhileMounted",true);
		check(!r,"enable raw writes for the claimed device");
		switch_enabled=!r;
		if(!r){
			r=blk_raw_write_begin(disk,&raw);
			check(!r,"start a raw write with another exclusive claimant");
			raw_started=!r;
		}
		if(raw_started){
			check(!blk_write_owner_unprotected(disk,0,data,sizeof(data),&raw,true),
				"write raw sectors through the independent claim");
			blk_raw_write_end(disk,&raw);
			raw_started=false;
		}
		r=blk_claim(disk,&other);
		check(r==EBUSY,"preserve the original claim after the raw write");
		if(!r)blk_release(disk,&other);
	}
	if(raw_started)blk_raw_write_end(disk,&raw);
	if(switch_enabled)check(!block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",false),
		"restore the mounted raw-claim switch");
	if(claimed)blk_release(disk,&claim);
	check(!del_disk(disk),"remove the mounted raw-claim fixture");
}

static int block_test_set_read_only(const char*name,bool read_only){
	char path[FILE_NAME_MAX+8];
	const uintn_t address=0x13000000U;
	file*fo=NULL;
	mm_struct*mm=NULL;
	int value=read_only?1:0;
	intn_t result=0;
	int length,r=0;
	length=snprintf(path,sizeof(path),"/dev/%s",name);
	if(length<0||(size_t)length>=sizeof(path)){
		r=ENAMETOOLONG;
		goto out;
	}
	if((r=file_open(NULL,&fo,path,FILE_READ)))goto out;
	if(!(mm=mm_new())){
		r=ENOMEM;
		goto out;
	}
	if((r=mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)))goto out;
	if((r=mm_copy_to_user(mm,address,&value,sizeof(value))))goto out;
	r=file_ioctl(fo,BLKROSET,address,mm,&result);
	out:
	if(mm)mm_unref(mm);
	if(fo)file_unref(fo);
	return r;
}

typedef struct block_switch_race{
	completion second_started;
	completion second_done;
	bool delayed;
	int first_error;
	int second_error;
}block_switch_race;

static block_switch_race*block_switch_active;

static void block_test_switch_hook(void){
	block_switch_race*race=__atomic_load_n(&block_switch_active,__ATOMIC_ACQUIRE);
	if(!race||__atomic_exchange_n(&race->delayed,true,__ATOMIC_ACQ_REL))return;
	complete_all(&race->second_started);
	(void)wait_for_completion_timeout(&race->second_done,100);
}

static int block_test_switch_first(void*data){
	block_switch_race*race=data;
	race->first_error=block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",true);
	if(!__atomic_exchange_n(&race->delayed,true,__ATOMIC_ACQ_REL))
		complete_all(&race->second_started);
	return 0;
}

static int block_test_switch_second(void*data){
	block_switch_race*race=data;
	int r=wait_for_completion(&race->second_started);
	race->second_error=r?:block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",false);
	complete_all(&race->second_done);
	return 0;
}

static void block_test_raw_write_switch_race(void){
	block_switch_race race={0};
	task*second=NULL,*first=NULL;
	bool second_started=false,first_started=false,allowed=true;
	int code=0;
	completion_init(&race.second_started,"raw-switch-second-start");
	completion_init(&race.second_done,"raw-switch-second-done");
	(void)block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",false);
	__atomic_store_n(&block_switch_active,&race,__ATOMIC_RELEASE);
#ifdef CONFIG_FULL_SELFTEST
	block_raw_write_test_set_hook(block_test_switch_hook);
#endif
	second=task_create_kernel_ex("raw-switch-second",block_test_switch_second,
		&race,TASK_PRIORITY_DEFAULT,false);
	first=task_create_kernel_ex("raw-switch-first",block_test_switch_first,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!second||!first){
		check(false,"create concurrent raw-write switch workers");
		goto out;
	}
	if(task_start(second))goto out;
	second_started=true;
	if(task_start(first)){
		complete_all(&race.second_started);
		goto out;
	}
	first_started=true;
	check(selftest_task_join(first,&code)==0&&!code&&first_started,
		"finish the first concurrent switch writer");
	first_started=false;
	check(selftest_task_join(second,&code)==0&&!code&&second_started,
		"finish the second concurrent switch writer");
	second_started=false;
	check(!race.first_error&&!race.second_error,
		"both concurrent switch writers complete");
	check(block_test_property_bool("/kernel/block",
		"AllowRawWriteWhileMounted",&allowed)&&!allowed&&
		!blk_raw_write_while_mounted_allowed(),
		"serialize property commit with the kernel policy update");
	out:
#ifdef CONFIG_FULL_SELFTEST
	block_raw_write_test_set_hook(NULL);
#endif
	__atomic_store_n(&block_switch_active,NULL,__ATOMIC_RELEASE);
	complete_all(&race.second_started);
	if(first_started)task_join(first,NULL);
	if(second_started)task_join(second,NULL);
	(void)block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",false);
}

static void block_test_dm_linear_raw_write_guard(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	dm_target target={0};
	gendisk*lower=NULL,*dm=NULL;
	file*folder=NULL,*raw=NULL;
	uint8_t data[BLOCK_SECTOR_SIZE];
	char path[FILE_NAME_MAX+8];
	int path_length;
	bool disk_added=false,mounted=false,target_owned=false;
	size_t done=0;
	int r=ENOMEM;
	if(!td){
		check(false,"allocate the dm-linear raw-write fixture");
		return;
	}
	memset(data,0xa5,sizeof(data));
	if((r=fat_test_disk_init(td,FAT_KIND_12)))goto out;
	td->disk.registered=false;
	strlcpy(td->disk.name,"dm-raw-lower",sizeof(td->disk.name));
	td->disk.dev=makedev(246,9);
	if((r=add_disk(&td->disk)))goto out;
	disk_added=true;
	if((r=file_mkdir(filesystem_get_root(),&folder,"dm-raw-write-mnt",0755)))goto out;
	if((r=filesystem_mount(folder,"fat","dm-raw-lower",&td->disk,NULL)))goto out;
	mounted=true;
	if(!(lower=blk_disk_get_by_name(td->disk.name))){
		r=ENODEV;
		goto out;
	}
	if((r=dm_target_linear(&target,0,td->disk.capacity,lower,0)))goto out;
	lower=NULL;
	target_owned=true;
	if((r=dm_create(NULL,&target,1,false,&dm)))goto out;
	target_owned=false;
	path_length=snprintf(path,sizeof(path),"/dev/%s",dm->name);
	if(path_length<0||(size_t)path_length>=sizeof(path)){
		r=ENAMETOOLONG;
		goto out;
	}
	if(!file_open(NULL,&raw,path,FILE_WRITE)&&raw){
		check(file_write(raw,data,sizeof(data),&done)==EBUSY&&!done,
			"reject dm-linear raw writes while the lower filesystem is mounted");
		file_unref(raw),raw=NULL;
	}else check(false,"open a dm-linear device for a guarded raw write");
	check(!block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",true),
		"enable mounted raw writes for the dm-linear test");
	if(!file_open(NULL,&raw,path,FILE_WRITE)&&raw){
		done=0;
		check(!file_set_pos(raw,(off_t)(dm->capacity-1U)*BLOCK_SECTOR_SIZE)&&
			!file_write(raw,data,sizeof(data),&done)&&done==sizeof(data),
			"propagate the enabled raw owner through dm-linear");
		file_unref(raw),raw=NULL;
	}else check(false,"open the dm-linear device after enabling the switch");
	check(!block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",false),
		"disable the switch after the dm-linear opt-in write");
	if(!file_open(NULL,&raw,path,FILE_WRITE)&&raw){
		done=0;
		check(file_write(raw,data,sizeof(data),&done)==EBUSY&&!done,
			"reject dm-linear raw writes again after disabling the switch");
		file_unref(raw),raw=NULL;
	}else check(false,"reopen the dm-linear device after disabling the switch");
	check(!filesystem_umount(folder),"unmount the dm-linear lower filesystem");
	mounted=false;
	file_unref(folder),folder=NULL;
	if(!file_open(NULL,&raw,path,FILE_WRITE)&&raw){
		done=0;
		check(!file_set_pos(raw,(off_t)(dm->capacity-1U)*BLOCK_SECTOR_SIZE)&&
			!file_write(raw,data,sizeof(data),&done)&&done==sizeof(data),
			"write the dm-linear device after the lower filesystem is unmounted");
		file_unref(raw),raw=NULL;
	}else check(false,"reopen the unmounted dm-linear device for writing");
	out:
	if(raw)file_unref(raw);
	if(target_owned&&target.device)dm_linear_target.release(&target);
	if(dm)dm_remove(dm);
	if(mounted)filesystem_umount(folder);
	if(folder)file_unref(folder);
	if(disk_added)del_disk(&td->disk);
	if(td)fat_test_disk_destroy(td);
	free(td);
	if(r)check(false,"complete the dm-linear raw-write lifecycle");
}

static void block_test_dm_linear_read_only_guard(void){
	gendisk*lower=NULL,*lower_ref=NULL,*dm=NULL;
	dm_target target={0};
	file*raw=NULL;
	uint8_t data[BLOCK_SECTOR_SIZE];
	char path[FILE_NAME_MAX+8];
	int path_length,r=ENOMEM;
	bool target_owned=false,lower_read_only=false;
	size_t done=0;
	memset(data,0xa5,sizeof(data));
	if((r=ramdisk_create("dm-ro-lower",makedev(246,10),
		16U*BLOCK_SECTOR_SIZE,&lower)))goto out;
	if(!(lower_ref=blk_disk_get_by_name("dm-ro-lower"))){
		r=ENODEV;
		goto out;
	}
	if((r=dm_target_linear(&target,0,lower->capacity,lower_ref,0)))goto out;
	lower_ref=NULL;
	target_owned=true;
	if((r=dm_create(NULL,&target,1,false,&dm)))goto out;
	target_owned=false;
	path_length=snprintf(path,sizeof(path),"/dev/%s",dm->name);
	if(path_length<0||(size_t)path_length>=sizeof(path)){
		r=ENAMETOOLONG;
		goto out;
	}
	if((r=block_test_set_read_only("dm-ro-lower",true)))goto out;
	lower_read_only=true;
	if(!file_open(NULL,&raw,path,FILE_WRITE)&&raw){
		done=0;
		check(file_write(raw,data,sizeof(data),&done)==EROFS&&!done,
			"reject a dm-linear write to a read-only lower device with the switch off");
		file_unref(raw),raw=NULL;
	}else check(false,"open the dm-linear device with the switch off");
	check(!block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",true),
		"enable the switch for the read-only dm-linear check");
	if(!file_open(NULL,&raw,path,FILE_WRITE)&&raw){
		done=0;
		check(file_write(raw,data,sizeof(data),&done)==EROFS&&!done,
			"never let the raw-write switch bypass a read-only lower device");
		file_unref(raw),raw=NULL;
	}else check(false,"open the dm-linear device with the switch enabled");
	check(!block_test_property_set_bool("/kernel/block",
		"AllowRawWriteWhileMounted",false),
		"disable the switch after the read-only dm-linear check");
	check(!block_test_set_read_only("dm-ro-lower",false),
		"restore the dm-linear lower device to writable");
	lower_read_only=false;
	r=0;
	out:
	if(raw)file_unref(raw);
	if(lower_read_only)(void)block_test_set_read_only("dm-ro-lower",false);
	if(target_owned&&target.device)dm_linear_target.release(&target);
	if(lower_ref)blk_disk_put(lower_ref);
	if(dm)dm_remove(dm);
	if(lower)del_disk(lower);
	if(r)check(false,"complete the read-only dm-linear lifecycle");
}

static void block_selftest(void){
	gendisk*d=NULL;
	uint8_t in[BLOCK_SECTOR_SIZE],out[BLOCK_SECTOR_SIZE];
	unsigned i;
	int r;
	passed=failed=0;
	log_debug("=== block self test start ===");
	for(i=0;i<sizeof(in);i++)in[i]=(uint8_t)i;
	memzero(out,sizeof(out));
	r=ramdisk_create("blk-test",makedev(241,0),BLOCK_SECTOR_SIZE*16,&d);
	check(r==0&&d,"create a RAM-backed disk");
	if(d){
		check(blk_write(d,2,in,sizeof(in))==0,"write one sector");
		check(blk_read(d,2,out,sizeof(out))==0&&memcmp(in,out,sizeof(in))==0,"read one sector");
		check(blk_read(d,d->capacity,out,sizeof(out))==EIO,"reject a request beyond capacity");
		d->read_only=true;
		check(blk_write(d,2,in,sizeof(in))==EROFS,"reject writes to a read-only disk");
		d->read_only=false;
		check(blk_flush(d)==0,"flush a RAM disk");
	}
	block_test_gpt_4096();
	block_test_direct_sync();
	block_test_no_direct();
	block_test_direct_large_sector();
	block_test_identity_lifetime();
	block_test_partition_formats();
	{
		gendisk*range_disk=NULL;
		unsigned char token=0;
		unsigned char data[BLOCK_SECTOR_SIZE]={0};
		if(!ramdisk_create("range-protect",makedev(241,48),16U*BLOCK_SECTOR_SIZE,&range_disk)){
			check(!blk_claim_range(range_disk,&range_disk,4U,4U),"claim one mount range");
			check(blk_write_protected_range(range_disk,3U,2U),"protect a request overlapping the mount range");
			check(!blk_write_protected_range(range_disk,8U,2U),"allow a disjoint physical range");
			check(blk_write(range_disk,4U,data,sizeof(data))==EBUSY,"reject an overlapping raw write");
			check(!blk_write_owner(range_disk,4U,data,sizeof(data),&range_disk),"allow the claim holder to write its range");
			check(blk_write_owner(range_disk,4U,data,sizeof(data),&token)==EBUSY,"reject a foreign holder write");
			check(!blk_raw_write_begin(range_disk,&token),"coordinate raw I/O alongside mounted ranges");
			check(!blk_write_owner(range_disk,4U,data,sizeof(data),&range_disk),"raw coordination preserves native holder writes");
			check(!blk_write_owner(range_disk,8U,data,sizeof(data),&token),"raw coordination allows disjoint writes");
			blk_raw_write_end(range_disk,&token);
			check(blk_claim_shared(range_disk)==EBUSY,"exclusive ranges reject whole-disk readers");
			bio_vec vec={.data=data,.len=sizeof(data)};
			bio request={.disk=range_disk,.sector=4U,.op=BIO_WRITE,.vecs=&vec,.vec_count=1};
			check(submit_bio(&request)==EBUSY,"validate vector-derived length before checking claims");
			check(blk_write(range_disk,8U,data,sizeof(data))==0,"allow a disjoint raw write");
			blk_release_range(range_disk,&range_disk,4U,4U);
			check(!blk_claim_range_shared(range_disk,&range_disk,4U,4U),"claim a shared read range");
			check(!blk_claim_range_shared(range_disk,&token,4U,4U),"allow overlapping read claims");
			check(!blk_claim_shared(range_disk),"whole-disk readers share read-only ranges");
			blk_release_shared(range_disk);
			check(blk_write_owner(range_disk,4U,data,sizeof(data),&range_disk)==EBUSY,"read claims forbid holder writes");
			blk_release_range(range_disk,&token,4U,4U);
			check(blk_claim_range(range_disk,&token,4U,4U)==EBUSY,"a remaining reader blocks exclusive claims");
			blk_release_range(range_disk,&range_disk,4U,4U);
			check(!blk_partition_add(range_disk,0,8U,4U,NULL,NULL),"publish an offset partition for range checks");
			gendisk*partition=range_disk->partitions[0];
			if(partition){
				check(!blk_claim_range(partition,&token,0,4U),"claim partition-relative sectors");
				check(blk_write(range_disk,8U,data,sizeof(data))==EBUSY,"parent writes observe partition claims");
				check(blk_write(partition,0,data,sizeof(data))==EBUSY,"partition writes observe their absolute range");
				check(!blk_write_owner(partition,0,data,sizeof(data),&token),"preserve the holder through partition dispatch");
				check(!blk_write(range_disk,0,data,sizeof(data)),"partition claims leave earlier sectors writable");
				blk_release_range(partition,&token,0,4U);
			}
			check(!blk_raw_write_begin(range_disk,&token),"release range for raw writes");
			check(!blk_write_owner(range_disk,0,data,sizeof(data),&token),"raw requests retain their whole-disk holder");
			check(blk_write(range_disk,0,data,sizeof(data))==EBUSY,"whole-disk claims reject foreign writes");
			blk_raw_write_end(range_disk,&token);
			del_disk(range_disk);
		}
	}
	block_test_nvme_identity();
	block_test_nvme_concurrent();
	block_test_probe_lifetime();
	block_test_fat_generation();
	block_test_media_sequence();
	block_test_links();
	block_test_mounted_raw_write_guard();
	block_test_mounted_raw_claim_guard();
	block_test_raw_write_switch_race();
	block_test_dm_linear_raw_write_guard();
	block_test_dm_linear_read_only_guard();
	log_info("=== block self test: %"FMT_S" passed, %"FMT_S" failed ===",passed,failed);
}

static int block_selftest_entry(void){
	block_selftest();
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(block,"block","block self test",block_selftest_entry,SELFTEST_DEFAULT);
