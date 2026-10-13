/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synthetic SCSI midlayer test
 */

#define TAG "scsi-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/storage/scsi.h>
#include"../../drivers/storage/scsi/scsi-internal.h"

#define TEST_BLOCKS 32
struct scsi_test_backend{
	uint8_t data[TEST_BLOCKS*BLOCK_SECTOR_SIZE];
	bool fail_io;
	bool large_capacity;
	unsigned commands;
};
static struct scsi_test_backend backend;

static int test_rw(scsi_command*cmd,uint64_t lba,uint32_t blocks,bool write){
	size_t bytes=(size_t)blocks*BLOCK_SECTOR_SIZE;
	if(cmd->device->target||cmd->device->lun)RET(ENODEV);
	if(backend.fail_io)RET(EIO);
	if(!blocks||lba>TEST_BLOCKS||blocks>TEST_BLOCKS-lba||cmd->data_len!=bytes)RET(EIO);
	if(write)memcpy(backend.data+lba*BLOCK_SECTOR_SIZE,cmd->data,bytes);
	else memcpy(cmd->data,backend.data+lba*BLOCK_SECTOR_SIZE,bytes);
	cmd->resid=0;
	return 0;
}

static int test_queue(scsi_command*cmd){
	uint8_t*data=cmd->data;
	uint64_t lba;
	uint32_t blocks;
	bool write;
	if(unlikely(!cmd||!cmd->device||cmd->device->target||cmd->device->lun))RET(ENODEV);
	backend.commands++;
	switch(cmd->cdb[0]){
		case SCSI_OP_TEST_UNIT_READY:return 0;
		case SCSI_OP_INQUIRY:
			if(cmd->direction!=SCSI_DATA_FROM_DEVICE||cmd->data_len<36)RET(EINVAL);
			memzero(data,cmd->data_len),data[2]=6,data[3]=2,data[4]=31;
			memcpy(data+8,"BIGFOOT ",8),memcpy(data+16,"SYNTHETIC DISK  ",16);
			memcpy(data+32,"0001",4),cmd->resid=0;
			return 0;
		case SCSI_OP_READ_CAPACITY_10:
			if(cmd->data_len!=8)RET(EINVAL);
			scsi_put_be32(data,backend.large_capacity?UINT32_MAX:TEST_BLOCKS-1);
			scsi_put_be32(data+4,BLOCK_SECTOR_SIZE),cmd->resid=0;
			return 0;
		case SCSI_OP_SERVICE_ACTION_IN:
			if((cmd->cdb[1]&0x1f)!=SCSI_SAI_READ_CAPACITY_16||cmd->data_len<12)RET(EINVAL);
			memzero(data,cmd->data_len),scsi_put_be64(data,UINT32_MAX+16ULL);
			scsi_put_be32(data+8,BLOCK_SECTOR_SIZE),cmd->resid=0;
			return 0;
		case SCSI_OP_READ_10:case SCSI_OP_WRITE_10:
			write=cmd->cdb[0]==SCSI_OP_WRITE_10;
			lba=scsi_get_be32(cmd->cdb+2),blocks=scsi_get_be16(cmd->cdb+7);
			return test_rw(cmd,lba,blocks,write);
		case SCSI_OP_READ_16:case SCSI_OP_WRITE_16:
			write=cmd->cdb[0]==SCSI_OP_WRITE_16;
			lba=scsi_get_be64(cmd->cdb+2),blocks=scsi_get_be32(cmd->cdb+10);
			return test_rw(cmd,lba,blocks,write);
		case SCSI_OP_SYNCHRONIZE_CACHE:return backend.fail_io?EIO:0;
		default:RET(ENOTSUP);
	}
}

static const scsi_host_template test_template={
	.name="synthetic-scsi",
	.queuecommand=test_queue,
};

static int scsi_selftest(void){
	static bool ran;
	static int result;
	scsi_host*h;
	scsi_device*d,*absent;
	uint8_t in[BLOCK_SECTOR_SIZE],out[BLOCK_SECTOR_SIZE],cdb[6]={0};
	uint64_t blocks;
	uint32_t size;
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	if(ran)return result;
	ran=true,memzero(&backend,sizeof(backend));
	log_info("=== SCSI self test start ===");
	h=scsi_host_alloc(&test_template,0);
	check(h!=NULL,"allocate host");
	if(!h)goto done;
	h->max_id=2,h->max_lun=1,h->max_sectors=8;
	check(scsi_add_host(h,NULL)==0,"register host");
	check(scsi_scan_host(h)==0&&h->device_count==1,"scan one present target");
	d=scsi_device_lookup(h,0,0),absent=scsi_device_lookup(h,1,0);
	check(d&&d->sector_size==BLOCK_SECTOR_SIZE&&d->logical_blocks==TEST_BLOCKS,"read inquiry and capacity");
	check(!absent,"ignore absent target");
	if(d){
		for(size_t i=0;i<sizeof(in);i++)in[i]=(uint8_t)(i^0xa5);
		memzero(out,sizeof(out));
		check(blk_write(&d->disk,3,in,sizeof(in))==0,"write through block layer");
		check(blk_read(&d->disk,3,out,sizeof(out))==0&&!memcmp(in,out,sizeof(in)),"read through block layer");
		check(blk_flush(&d->disk)==0,"synchronize cache");
		backend.large_capacity=true;
		check(scsi_read_capacity(d,&blocks,&size)==0&&blocks==UINT32_MAX+17ULL&&size==BLOCK_SECTOR_SIZE,"READ CAPACITY(16) fallback");
		backend.large_capacity=false,backend.fail_io=true;
		check(blk_read(&d->disk,0,out,sizeof(out))==EIO,"propagate transport error");
		backend.fail_io=false;
		check(scsi_execute(d,cdb,0,SCSI_DATA_NONE,NULL,0,NULL)==EINVAL,"reject malformed command");
	}
	check(backend.commands>=8,"commands reached host transport");
	scsi_device_put(d),d=NULL;
	check(scsi_remove_host(h)==0&&!h->registered&&!h->devices,"remove host and unpublish discovered disks");
	scsi_host_free(h),h=NULL;
done:
	if(h){
		(void)scsi_remove_host(h);
		scsi_host_free(h);
	}
	result=failed?EIO:0;
	log_info("=== SCSI self test done: %u passed, %u failed ===",passed,failed);
	#undef check
	return result;
}

REGISTER_DRIVER_SELFTEST(scsi,"scsi","SCSI self test",scsi_selftest,SELFTEST_DEFAULT);
