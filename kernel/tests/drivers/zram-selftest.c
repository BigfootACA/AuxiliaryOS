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

static void zram_random_page(uint8_t*data,uint32_t seed,size_t zero_tail){
	uint32_t state=seed;
	for(size_t i=0;i<PAGE_SIZE;i++){
		state^=state<<13;
		state^=state>>17;
		state^=state<<5;
		data[i]=(uint8_t)state;
	}
	if(zero_tail<PAGE_SIZE)memzero(data+PAGE_SIZE-zero_tail,zero_tail);
}

static int zram_selftest(void){
	zram_device*z=NULL;
	zram_device*fragmented=NULL;
	gendisk*d=NULL;
	uint8_t*input=NULL,*output=NULL,*candidate=NULL;
	zram_stats stats;
	size_t mem_used,old_size,free_tail,candidate_size=PAGE_SIZE;
	size_t decompress_allocations;
	bool candidate_found=false;
	int r;
	passed=failed=0;
	input=malloc(PAGE_SIZE),output=malloc(PAGE_SIZE),candidate=malloc(PAGE_SIZE);
	check(input&&output&&candidate,"allocate zram page fixtures");
	if(!input||!output||!candidate)goto out;
	r=zram_create("zram-test",makedev(ZRAM_MAJOR,1),8U*PAGE_SIZE,&z);
	check(!r&&z,"create a compressed RAM disk");
	if(r)goto out;
	check(zram_decompress_ready(z),"prepare the first decompression workspace");
	decompress_allocations=zram_decompress_allocations(z);
	check(decompress_allocations>0,"account the prepared decompression allocations");
	check(!zram_get_stats(z,&stats)&&stats.mem_used_total>zram_disksize(z)&&
		stats.mem_used_max==stats.mem_used_total&&
		stats.mem_limit==stats.mem_used_total,
		"account the resident pool before storing pages");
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
		"write a compressed page");
	memset(output,0,PAGE_SIZE);
	r=blk_read(d,2U*ZRAM_TEST_PAGE_SECTORS,output,PAGE_SIZE);
	check(!r&&
		!memcmp(input,output,PAGE_SIZE),"read back compressed page data");
	check(zram_decompress_allocations(z)==decompress_allocations,
		"first compressed read performs no allocation");
	check(!zram_get_stats(z,&stats)&&stats.pages_stored==3U&&
		stats.orig_data_size==3U*PAGE_SIZE&&stats.same_pages==2U&&
		stats.huge_pages==0U&&stats.compr_data_size>0&&
		stats.compr_data_size<PAGE_SIZE,
		"account stored and compressed page data");
	check(stats.mem_used_total>zram_disksize(z)&&
		stats.mem_used_max==stats.mem_used_total&&
		stats.mem_limit==stats.mem_used_total,
		"account resident zram memory and limit");
	zram_random_page(input,0x12345678U,0);
	check(!blk_write(d,3U*ZRAM_TEST_PAGE_SECTORS,input,PAGE_SIZE),
		"write an incompressible page");
	memset(output,0,PAGE_SIZE);
	check(!blk_read(d,3U*ZRAM_TEST_PAGE_SECTORS,output,PAGE_SIZE)&&
		!memcmp(input,output,PAGE_SIZE),"read back the huge page");
	check(!zram_get_stats(z,&stats)&&stats.pages_stored==4U&&
		stats.huge_pages==1U&&stats.compr_data_size>=PAGE_SIZE,
		"account huge page storage separately");
	check(!zram_clone_page(z,2U,3U),"clone a compressed page");
	for(size_t i=0;i<PAGE_SIZE;i++)input[i]=(uint8_t)(i*37U+11U);
	memset(output,0,PAGE_SIZE);
	check(!zram_read_page(z,3U,output)&&!memcmp(input,output,PAGE_SIZE),
		"read back a cloned compressed page");
	check(zram_discard_page(z,3U),"discard the cloned page");
	r=zram_create("zram-fragment",makedev(ZRAM_MAJOR,2),4U*PAGE_SIZE,
		&fragmented);
	check(!r&&fragmented,"create a fragmented pool fixture");
	if(fragmented){
		zram_random_page(input,0x11111111U,0);
		check(!zram_store_page(fragmented,0,input),"store the first full pool page");
		for(size_t i=0;i<PAGE_SIZE;i++)input[i]=(uint8_t)(i*37U+11U);
		check(!zram_store_page(fragmented,1,input),"store the replaceable compressed page");
		zram_random_page(input,0x22222222U,0);
		check(!zram_store_page(fragmented,2,input),"store the second full pool page");
		zram_random_page(input,0x33333333U,0);
		check(!zram_store_page(fragmented,3,input),"store the third full pool page");
		check(!zram_get_stats(fragmented,&stats)&&stats.pages_stored==4U&&
			stats.huge_pages==3U,"prepare a fragmented replacement pool");
		old_size=(size_t)(stats.compr_data_size-3U*PAGE_SIZE);
		free_tail=PAGE_SIZE-old_size;
		zram_random_page(candidate,0x44444444U,0);
		candidate_found=candidate_size>free_tail;
		check(candidate_found,"find a replacement page larger than the free tail");
		if(candidate_found){
			r=zram_store_page(fragmented,1,candidate);
			check(!r,"replace a fragmented page using its old slot capacity");
			if(!r){
				memzero(output,PAGE_SIZE);
				check(!zram_read_page(fragmented,1,output)&&
					!memcmp(candidate,output,PAGE_SIZE),
					"read back the compacted replacement page");
			}
		}
	}
	check(!zram_get_stats(z,&stats),"refresh primary device statistics");
	mem_used=stats.mem_used_total;
	check(zram_set_mem_limit(z,mem_used+1U)==EINVAL,
		"reject a limit beyond the backing pool");
	check(mem_used>PAGE_SIZE&&stats.mem_used_max==mem_used&&
		zram_set_mem_limit(z,mem_used-1U)==EBUSY,
		"reject a memory limit below current usage");
	check(!zram_set_mem_limit(z,mem_used),"set a bounded memory limit");
	for(size_t i=0;i<PAGE_SIZE;i++)input[i]=(uint8_t)(i*53U+7U);
	check(!blk_write(d,2U*ZRAM_TEST_PAGE_SECTORS,input,PAGE_SIZE),
		"allow replacement within the resident memory limit");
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
		stats.pages_stored==2U&&stats.mem_used_total==mem_used&&
		stats.mem_used_max==mem_used,"account discard and resident memory");
	check(!zram_reset(z)&&!zram_get_stats(z,&stats)&&!stats.pages_stored&&
		stats.mem_limit==mem_used,"reset data and preserve the limit");
out:
	if(d)blk_disk_put(d);
	if(z){
		r=zram_destroy(z);
		check(!r,"remove the compressed RAM disk");
	}
	if(fragmented){
		r=zram_destroy(fragmented);
		check(!r,"remove the fragmented pool fixture");
	}
	free(candidate),free(output),free(input);
	log_info("zram self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(zram,"zram","compressed swap block device",zram_selftest,
	SELFTEST_DEFAULT);
