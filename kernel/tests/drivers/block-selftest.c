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
#include<kernel/storage/block.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static size_t passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static void block_test_store_le32(uint8_t*data,uint32_t value){
	data[0]=(uint8_t)value;
	data[1]=(uint8_t)(value>>8);
	data[2]=(uint8_t)(value>>16);
	data[3]=(uint8_t)(value>>24);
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

static void block_selftest(void){
	gendisk*d=NULL;
	uint8_t in[BLOCK_SECTOR_SIZE],out[BLOCK_SECTOR_SIZE];
	unsigned i;
	int r;
	passed=failed=0;
	log_info("=== block self test start ===");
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
	log_info("=== block self test: %"FMT_S" passed, %"FMT_S" failed ===",passed,failed);
}

static int block_selftest_entry(void){
	block_selftest();
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(block,"block","block self test",block_selftest_entry,SELFTEST_DEFAULT);
