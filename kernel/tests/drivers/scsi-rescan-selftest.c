/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "scsi-rescan-test"
#include<defines.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/scsi.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/block/block-partition-private.h"
#include"../../drivers/storage/scsi/scsi-internal.h"

#define RESCAN_BLOCKS 32U

static struct{
	uint8_t data[RESCAN_BLOCKS*BLOCK_SECTOR_SIZE];
	uint32_t blocks;
	uint32_t sector_size;
}backend={.blocks=RESCAN_BLOCKS,.sector_size=BLOCK_SECTOR_SIZE};

static int rescan_queue(scsi_command*cmd){
	uint8_t*data=cmd->data;
	uint64_t lba;
	uint32_t blocks;
	switch(cmd->cdb[0]){
		case SCSI_OP_TEST_UNIT_READY:return 0;
		case SCSI_OP_INQUIRY:
			if(cmd->data_len<36U)RET(EINVAL);
			memzero(data,cmd->data_len);
			data[2]=6,data[3]=2,data[4]=31;
			memcpy(data+8,"BIGFOOT ",8);
			memcpy(data+16,"RESCAN DISK     ",16);
			memcpy(data+32,"0001",4);
			cmd->resid=0;
			return 0;
		case SCSI_OP_READ_CAPACITY_10:
			if(cmd->data_len!=8U)RET(EINVAL);
			scsi_put_be32(data,backend.blocks-1U);
			scsi_put_be32(data+4,backend.sector_size);
			cmd->resid=0;
			return 0;
		case SCSI_OP_MODE_SENSE_6:
			if(cmd->data_len<3U)RET(EINVAL);
			memzero(data,cmd->data_len);
			data[0]=(uint8_t)(cmd->data_len-1U);
			cmd->resid=0;
			return 0;
		case SCSI_OP_MODE_SENSE_10:
			if(cmd->data_len<4U)RET(EINVAL);
			memzero(data,cmd->data_len);
			data[1]=(uint8_t)(cmd->data_len-2U);
			cmd->resid=0;
			return 0;
		case SCSI_OP_READ_10:
		case SCSI_OP_WRITE_10:
			lba=scsi_get_be32(cmd->cdb+2);
			blocks=scsi_get_be16(cmd->cdb+7);
			if(!blocks||lba>RESCAN_BLOCKS||
				blocks>RESCAN_BLOCKS-lba||
				cmd->data_len!=(size_t)blocks*BLOCK_SECTOR_SIZE)RET(EIO);
			if(cmd->cdb[0]==SCSI_OP_WRITE_10)
				memcpy(backend.data+lba*BLOCK_SECTOR_SIZE,
					data,(size_t)blocks*BLOCK_SECTOR_SIZE);
			else memcpy(data,backend.data+lba*BLOCK_SECTOR_SIZE,
				(size_t)blocks*BLOCK_SECTOR_SIZE);
			cmd->resid=0;
			return 0;
		default:RET(ENOTSUP);
	}
}

static const scsi_host_template rescan_template={
	.name="synthetic-scsi-rescan",
	.queuecommand=rescan_queue,
};

static int scsi_rescan_partition_selftest(void){
	scsi_host*h=NULL;
	scsi_device*d=NULL;
	gendisk*p0,*p1;
	unsigned passed=0,failed=0;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	h=scsi_host_alloc(&rescan_template,0);
	check(h!=NULL,"allocate the rescan host");
	if(!h)goto done;
	h->max_id=1,h->max_lun=1,h->max_sectors=8;
	check(!scsi_add_host(h,NULL),"register the rescan host");
	check(!scsi_scan_host(h),"scan the rescan target");
	d=scsi_device_lookup(h,0,0);
	check(d&&d->disk.capacity==RESCAN_BLOCKS&&d->sector_size==BLOCK_SECTOR_SIZE,
		"publish the initial disk geometry");
	if(!d)goto done;
	check(!blk_partition_add(&d->disk,0,0U,4U,"rescan-a",NULL),
		"publish the first bounded partition");
	check(!blk_partition_add(&d->disk,1,8U,4U,"rescan-b",NULL),
		"publish the second bounded partition");
	p0=d->disk.partitions[0],p1=d->disk.partitions[1];
	check(p0&&p1&&p0->capacity==4U&&p1->capacity==4U,
		"partition lengths start at their GPT sizes");
	backend.blocks=RESCAN_BLOCKS,backend.sector_size=BLOCK_SECTOR_SIZE;
	check(!scsi_rescan_target(h,0,0),"rescan without a media change");
	if(p0&&p1)log_debug("rescan capacities p0=%llu p1=%llu",
		(unsigned long long)p0->capacity,(unsigned long long)p1->capacity);
	check(p0&&p1&&p0->capacity==4U&&p1->capacity==4U,
		"a no-op rescan preserves every partition length");
	check(blk_write(p0,0,backend.data,BLOCK_SECTOR_SIZE)==0,
		"the first partition remains writable");
	check(blk_write(p0,4,backend.data,BLOCK_SECTOR_SIZE)==EIO,
		"the first partition cannot grow into the second");
	backend.blocks=10U;
	check(!scsi_rescan_target(h,0,0)&&d->disk.capacity==10U,
		"shrink the whole disk");
	check(p0&&p1&&p0->capacity==4U&&p1->capacity==2U,
		"shrink clamps only the partition crossing the new end");
	backend.blocks=RESCAN_BLOCKS;
	check(!scsi_rescan_target(h,0,0)&&d->disk.capacity==RESCAN_BLOCKS,
		"restore the whole disk");
	check(p0&&p1&&p0->capacity==4U&&p1->capacity==4U,
		"restore keeps the original GPT partition lengths");
	backend.sector_size=4096U;
	check(scsi_rescan_target(h,0,0)==EINVAL,
		"reject a logical sector-size change");
	check(d->disk.capacity==RESCAN_BLOCKS&&d->sector_size==BLOCK_SECTOR_SIZE&&
		p0&&p1&&p0->capacity==4U&&p1->capacity==4U,
		"a rejected geometry change preserves the published state");
	check(d->disk.read_only&&d->disk.hardware_read_only&&
		d->write_protected&&!d->write_protected_known&&
		p0&&p0->read_only&&p1&&p1->read_only,
		"a rejected sector-size change fails the disk closed");
	check(blk_write(&d->disk,0,backend.data,BLOCK_SECTOR_SIZE)==EROFS,
		"a rejected sector-size change rejects writes");
done:
	if(d)scsi_device_put(d);
	if(h){
		(void)scsi_remove_host(h);
		scsi_host_free(h);
	}
	log_info("=== SCSI rescan partition self test: %u passed, %u failed ===",
		passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(scsi_rescan,"scsi-rescan",
	"SCSI rescan partition self test",scsi_rescan_partition_selftest,
	SELFTEST_DEFAULT);
