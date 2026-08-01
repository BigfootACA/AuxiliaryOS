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
#include<kernel/block.h>
#include<kernel/log.h>

static size_t passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

void block_selftest(void){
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
	log_info("=== block self test: %"FMT_S" passed, %"FMT_S" failed ===",passed,failed);
}
