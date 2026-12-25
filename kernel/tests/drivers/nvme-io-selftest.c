/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "nvme-io-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/tests/selftest.h>

/* Only a disk carrying this serial is overwritten. */
#define NVME_IO_TEST_SERIAL "aux-nvme-io-test"
/* Beyond one command of any controller. */
#define NVME_IO_TEST_MAX (300U*1024U)
/* More commands than the I/O queue depth, so both rings and the phase wrap. */
#define NVME_IO_TEST_LOOPS 200U

static int roundtrip(gendisk*disk,sector_t sector,uint8_t*data,size_t bytes,unsigned seed){
	int r;
	for(size_t i=0;i<bytes;i++)data[i]=(uint8_t)(seed+i*37U+(i>>9));
	if((r=blk_write(disk,sector,data,bytes)))return r;
	memset(data,0,bytes);
	if((r=blk_read(disk,sector,data,bytes)))return r;
	for(size_t i=0;i<bytes;i++)if(data[i]!=(uint8_t)(seed+i*37U+(i>>9)))return EILSEQ;
	return 0;
}

static int nvme_io_selftest(void){
	/* One page, two pages, a PRP list and more than one command. */
	static const size_t sizes[]={512U,4096U,8192U,65536U,131072U,NVME_IO_TEST_MAX};
	unsigned passed=0,failed=0;
	gendisk*disk=blk_disk_get_by_name("nvme0n1");
	blk_disk_identity*identity=disk?blk_disk_identity_get(disk):NULL;
	uint8_t*data=NULL;
	int r=0;
	if(!identity||strcmp(identity->serial,NVME_IO_TEST_SERIAL)){
		log_info("skipped: no NVMe disk with serial " NVME_IO_TEST_SERIAL);
		r=ENODEV;
		goto out;
	}
	if(!(data=malloc(NVME_IO_TEST_MAX))){
		r=ENOMEM;
		goto out;
	}
	for(unsigned i=0;!r&&i<ARRAY_SIZE(sizes);i++)
		r=roundtrip(disk,(sector_t)i*512U,data,sizes[i],i+1U);
	for(unsigned i=0;!r&&i<NVME_IO_TEST_LOOPS;i++)
		r=roundtrip(disk,4096U+i,data,BLOCK_SECTOR_SIZE,i);
	if(!r)r=blk_flush(disk);
	if(r){
		failed++;
		log_error("FAIL: NVMe write and read back: %s",strerror(r));
		/* A failed controller reports ENODEV, which must not count as a skip. */
		r=EIO;
	}else passed++;
	log_info("NVMe I/O self test done: %u passed, %u failed",passed,failed);
out:
	free(data);
	if(identity)blk_disk_identity_put(disk);
	if(disk)blk_disk_put(disk);
	return r;
}

REGISTER_DRIVER_SELFTEST(nvme_io,"nvme-io",
	"NVMe write and read back on a dedicated disk",nvme_io_selftest,
	SELFTEST_EXPLICIT|SELFTEST_ALLOW_ENODEV);
