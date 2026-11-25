/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "zram-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/storage/zram.h>
#include<kernel/tests/selftest.h>

#define ZRAM_TEST_PAGE_SECTORS (PAGE_SIZE/BLOCK_SECTOR_SIZE)

static unsigned passed,failed;

static void check(bool ok,const char*name){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",name);
}

static int zram_selftest(void){
	zram_device*z=NULL;
	gendisk*d=NULL;
	uint8_t*input=NULL,*output=NULL;
	zram_stats stats;
	size_t mem_used;
	int r;
	passed=failed=0;
	input=malloc(PAGE_SIZE),output=malloc(PAGE_SIZE);
	check(input&&output,"allocate zram page fixtures");
	if(!input||!output)goto out;
	r=zram_create("zram-test",makedev(ZRAM_MAJOR,1),8U*PAGE_SIZE,&z);
	check(!r&&z,"create a compressed RAM disk");
	if(r)goto out;
	d=blk_disk_get_by_name("zram-test");
	check(d!=NULL,"publish the compressed RAM disk in the block registry");
	if(!d)goto out;
	memzero(input,PAGE_SIZE);
	check(!blk_write(d,0,input,PAGE_SIZE),"write a same-filled page");
	memset(input,0x5a,PAGE_SIZE);
	check(!blk_write(d,ZRAM_TEST_PAGE_SECTORS,input,PAGE_SIZE),
		"write a second same-filled page");
	for(size_t i=0;i<PAGE_SIZE;i++)input[i]=(uint8_t)(i*37U+11U);
	check(!blk_write(d,2U*ZRAM_TEST_PAGE_SECTORS,input,PAGE_SIZE),
		"write an incompressible page");
	memset(output,0,PAGE_SIZE);
	r=blk_read(d,2U*ZRAM_TEST_PAGE_SECTORS,output,PAGE_SIZE);
	check(!r&&
		!memcmp(input,output,PAGE_SIZE),"read back compressed page data");
	check(!zram_get_stats(z,&stats)&&stats.pages_stored==3U&&
		stats.orig_data_size==3U*PAGE_SIZE&&stats.same_pages==2U&&
		stats.huge_pages==0U,"account stored and same-filled pages");
	check(!zram_clone_page(z,2U,3U),"clone a compressed page");
	memset(output,0,PAGE_SIZE);
	check(!zram_read_page(z,3U,output)&&!memcmp(input,output,PAGE_SIZE),
		"read back a cloned compressed page");
	check(zram_discard_page(z,3U),"discard the cloned page");
	mem_used=stats.mem_used_total;
	check(zram_set_mem_limit(z,zram_disksize(z)+1U)==EINVAL,
		"reject a limit beyond the backing pool");
	check(mem_used>0&&zram_set_mem_limit(z,mem_used-1U)==EBUSY,
		"reject a memory limit below current usage");
	check(!zram_set_mem_limit(z,mem_used),"set a bounded memory limit");
	for(size_t i=0;i<PAGE_SIZE;i++)input[i]=(uint8_t)(i*53U+7U);
	check(blk_write(d,3U*ZRAM_TEST_PAGE_SECTORS,input,PAGE_SIZE)==ENOSPC,
		"reject a write over the memory limit");
	check(blk_write(d,1,input,PAGE_SIZE)==EINVAL,
		"reject a non-page-aligned request");
	check(blk_read(d,8U*ZRAM_TEST_PAGE_SECTORS,output,PAGE_SIZE)==EIO,
		"reject a request past the disk capacity");
	check(zram_store_page(z,8,input)==EINVAL,"reject an invalid page index");
	check(zram_read_page(z,8,output)==EINVAL,"reject an invalid page read");
	check(zram_store_page(z,0,NULL)==EINVAL,"reject a NULL page write");
	check(zram_read_page(z,0,NULL)==EINVAL,"reject a NULL page read");
	check(zram_clone_page(z,8,0)==EINVAL,"reject an invalid clone source");
	check(zram_discard_page(z,1U),"discard a stored page");
	memset(output,0xff,PAGE_SIZE);
	check(!zram_read_page(z,1U,output)&&!memchr(output,0xff,PAGE_SIZE),
		"read a discarded page as zeroes");
	check(!zram_get_stats(z,&stats)&&stats.notify_free==2U&&
		stats.pages_stored==2U,"account discard notification and pages");
	check(!zram_reset(z)&&!zram_get_stats(z,&stats)&&!stats.pages_stored&&
		stats.mem_limit==mem_used,"reset data and preserve the limit");
out:
	if(d)blk_disk_put(d);
	if(z){
		r=zram_destroy(z);
		check(!r,"remove the compressed RAM disk");
	}
	free(output),free(input);
	log_info("zram self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(zram,"zram","compressed swap block device",zram_selftest,
	SELFTEST_DEFAULT);
