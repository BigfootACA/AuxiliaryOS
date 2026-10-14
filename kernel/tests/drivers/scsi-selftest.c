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
#include"../../drivers/storage/block/block-partition-private.h"
#include<kernel/fs/devtmpfs.h>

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

struct scsi_identity_backend {
	unsigned int id;
	unsigned int last_lun;
	uint64_t last_lba;
};

static int scsi_identity_queue(scsi_command *cmd)
{
	struct scsi_identity_backend *state = cmd->device->host->hostdata;

	if (cmd->direction != SCSI_DATA_FROM_DEVICE)
		RET(ENOTSUP);
	if (cmd->cdb[0] == SCSI_OP_READ_10)
		state->last_lba = scsi_get_be32(cmd->cdb + 2);
	else if (cmd->cdb[0] == SCSI_OP_READ_16)
		state->last_lba = scsi_get_be64(cmd->cdb + 2);
	else
		RET(ENOTSUP);
	state->last_lun = cmd->device->lun;
	memset(cmd->data, state->id + state->last_lun + state->last_lba, cmd->data_len);
	cmd->resid = 0;
	return 0;
}

static const scsi_host_template identity_template = {
	.name = "synthetic-scsi-identity",
	.queuecommand = scsi_identity_queue,
};

static int scsi_identity_read(gendisk *disk, off_t offset, uint64_t lba)
{
	scsi_device *device = disk->private;
	struct scsi_identity_backend *state = device->host->hostdata;
	file node = { .type = FILE_BLOCK, .rdev = disk->dev, .flags = FILE_READ };
	uint8_t data[BLOCK_SECTOR_SIZE];
	size_t received = 0;
	int r;

	state->last_lun = UINT_MAX;
	state->last_lba = UINT64_MAX;
	r = devfs_bind(&node);
	if (r)
		return r;
	if (node.private != disk) {
		r = EIO;
	} else {
		node.pos = offset;
		r = node.ops->read(&node, data, sizeof(data), &received);
		if (!r && (received != sizeof(data) || state->last_lun != device->lun ||
			   state->last_lba != lba ||
			   data[0] != (uint8_t)(state->id + device->lun + lba)))
			r = EIO;
	}
	if (node.ops->close(&node) && !r)
		r = EIO;
	return r;
}

static void scsi_test_identity(unsigned int *passed, unsigned int *failed)
{
	static scsi_host hosts[2];
	static scsi_device units[3];
	static struct scsi_identity_backend states[2];
	static const unsigned int partitions[] = { 0, 15, 69 };
	static const sector_t starts[] = { 8, 16, 32 };
	unsigned int added = 0;
	dev_t saved_dev;
	char saved_name[sizeof(units[0].disk.name)];
	#define identity_check(c, w) do { \
		if (c) { \
			(*passed)++; \
		} else { \
			(*failed)++; \
			log_error("FAIL: %s", w); \
		} \
	} while (0)

	memzero(hosts, sizeof(hosts));
	memzero(units, sizeof(units));
	memzero(states, sizeof(states));
	for (unsigned int i = 0; i < ARRAY_SIZE(hosts); i++) {
		states[i].id = 0x20 + i * 0x10;
		hosts[i].hostdata = &states[i];
		hosts[i].template = &identity_template;
		hosts[i].online = true;
		hosts[i].max_sectors = 8;
		mutex_init(&hosts[i].lock, "scsi-identity");
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(units); i++) {
		units[i].host = &hosts[i != 0];
		units[i].lun = i == 2;
		units[i].type = i == 2 ? SCSI_TYPE_ROM : SCSI_TYPE_DISK;
		units[i].online = true;
		units[i].logical_blocks = 128;
		units[i].sector_size = BLOCK_SECTOR_SIZE;
		if (scsi_disk_add(&units[i])) {
			identity_check(false, "publish synthetic disks on distinct SCSI hosts");
			goto cleanup;
		}
		added++;
		identity_check(scsi_identity_read(&units[i].disk, 0, 0) == 0,
			       "bind a SCSI node to its own host and LUN before reading");
	}
	identity_check(units[0].disk.dev != units[1].disk.dev &&
		       units[0].disk.dev != units[2].disk.dev &&
		       units[1].disk.dev != units[2].disk.dev,
		       "keep disk and ROM identities distinct across SCSI hosts");
	saved_dev = units[0].disk.dev;
	memcpy(saved_name, units[0].disk.name, sizeof(saved_name));
	identity_check(scsi_disk_add(&units[0]) == EEXIST && units[0].disk.dev == saved_dev &&
		       !strcmp(units[0].disk.name, saved_name),
		       "preserve a published SCSI identity on duplicate registration");
	units[0].disk.dev = saved_dev;
	memcpy(units[0].disk.name, saved_name, sizeof(saved_name));
	for (unsigned int i = 0; i < 2; i++) {
		for (unsigned int j = 0; j < ARRAY_SIZE(partitions); j++) {
			gendisk *partition;
			int r;

			r = blk_partition_add(&units[i].disk, partitions[j], starts[j],
					      16, NULL, NULL);
			identity_check(!r, "publish legacy and extended SCSI partitions");
			if (!r) {
				partition = units[i].disk.partitions[partitions[j]];
				identity_check(scsi_identity_read(partition, BLOCK_SECTOR_SIZE,
							 starts[j] + 1) == 0,
					       "route each partition through its own disk and start offset");
			}
		}
	}
cleanup:
	while (added)
		identity_check(scsi_disk_remove(&units[--added]) == 0,
			       "unpublish synthetic SCSI identities and partitions");
	#undef identity_check
}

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
	scsi_test_identity(&passed, &failed);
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
