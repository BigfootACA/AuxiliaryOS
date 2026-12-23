/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synthetic SCSI midlayer test
 */

#define TAG "scsi-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/core/board-serial.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#undef TAG
#include"../../drivers/storage/ufs/ufs-qcom/ufs-qcom.h"
#undef TAG
#define TAG "scsi-test"
#include"../../drivers/storage/scsi/scsi-internal.h"
#include"../../drivers/storage/block/block-partition-private.h"
#include<kernel/fs/devtmpfs.h>

#define TEST_BLOCKS 32
struct scsi_test_backend{
	uint8_t data[TEST_BLOCKS*BLOCK_SECTOR_SIZE];
	bool fail_io;
	bool large_capacity;
	bool write_protected;
	bool fail_mode_sense;
	bool vpd_b0;
	bool vpd_b2;
	bool lbpu;
	bool lbprz;
	bool fail_rc16;
	uint8_t physical_block_exp;
	bool prepare_fail;
	bool prepare_write_protected;
	bool rsoc_support;
	uint32_t unmap_blocks;
	uint32_t unmap_granularity;
	unsigned unmap_calls;
	uint8_t unmap_parameter[24];
	bool fail_mode_sense_6_only;
	bool mode_sense_10_short;
	bool hold_mode_sense;
	completion mode_entered;
	completion mode_release;
	bool transport_wp_known;
	bool transport_wp;
	bool transport_wp_report;
	unsigned mode_sense_6_calls;
	unsigned mode_sense_10_calls;
	uint8_t mode_sense_response[QCOM_UFS_UPIU_SIZE];
	uint8_t mode_sense_ocs;
	uint8_t mode_sense_snapshot_response[QCOM_UFS_UPIU_SIZE];
	uint8_t mode_sense_snapshot_ocs;
	uint8_t mode_sense_snapshot_status;
	uint8_t mode_sense_failure_cdb[SCSI_MAX_CDB_SIZE];
	unsigned mode_sense_failure_cdb_len;
	int mode_sense_failure_error;
	bool mode_sense_snapshot_valid;
	bool mode_sense_failure_seen;
	unsigned rc16_calls;
	unsigned commands;
};
static struct scsi_test_backend backend;

static int test_rw(scsi_command*cmd,uint64_t lba,uint32_t blocks,bool write){
	size_t bytes=(size_t)blocks*BLOCK_SECTOR_SIZE;
	if(cmd->device->target||
		(cmd->device->lun&&cmd->device->lun!=SCSI_WLUN_BOOT_FIRST))RET(ENODEV);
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
	if(unlikely(!cmd||!cmd->device||cmd->device->target||
		(cmd->device->lun&&cmd->device->lun!=SCSI_WLUN_BOOT_FIRST)))RET(ENODEV);
	backend.commands++;
	switch(cmd->cdb[0]){
		case SCSI_OP_TEST_UNIT_READY:return 0;
		case SCSI_OP_INQUIRY:
			if(cmd->direction!=SCSI_DATA_FROM_DEVICE)RET(EINVAL);
			if(cmd->cdb[1]&1U){
				if(cmd->cdb[2]==0xb2U&&backend.vpd_b2){
					if(cmd->data_len<8U)RET(EINVAL);
					memzero(data,cmd->data_len);
					data[1]=0xb2U,data[3]=4U;
					data[5]=backend.lbpu?0x80U:0U;
					cmd->resid=0;
					return 0;
				}
				if(cmd->cdb[2]==0xb0U&&backend.vpd_b0){
					if(cmd->data_len<32U)RET(EINVAL);
					memzero(data,cmd->data_len);
					data[1]=0xb0U,data[3]=28U;
					scsi_put_be32(data+20,backend.unmap_blocks);
					scsi_put_be32(data+24,1);
					scsi_put_be32(data+28,backend.unmap_granularity);
					cmd->resid=0;
					return 0;
				}
				RET(ENOTSUP);
			}
			if(cmd->data_len<36)RET(EINVAL);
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
			backend.rc16_calls++;
			if(backend.fail_rc16)RET(ENOTSUP);
			memzero(data,cmd->data_len);
			scsi_put_be64(data,backend.large_capacity?UINT32_MAX+16ULL:TEST_BLOCKS-1U);
			scsi_put_be32(data+8,BLOCK_SECTOR_SIZE);
			data[13]=backend.physical_block_exp&0xfU;
			data[14]=backend.lbprz?0xc0U:0U,cmd->resid=0;
			return 0;
		case SCSI_OP_UNMAP:
			if(!backend.lbpu||cmd->data_len!=24U||cmd->cdb[8]!=24U)RET(EINVAL);
			if(scsi_get_be16(data)!=22U||scsi_get_be16(data+2)!=16U)RET(EINVAL);
			memcpy(backend.unmap_parameter,data,sizeof(backend.unmap_parameter));
			backend.unmap_calls++;
			cmd->resid=0;
			return 0;
		case SCSI_OP_MODE_SENSE_6:
			backend.mode_sense_6_calls++;
			if(backend.fail_mode_sense||backend.fail_mode_sense_6_only){
				memzero(backend.mode_sense_response,sizeof(backend.mode_sense_response));
				backend.mode_sense_response[0]=UFS_UPIU_RESPONSE;
				backend.mode_sense_response[1]=(uint8_t)(backend.mode_sense_6_calls+
					backend.mode_sense_10_calls);
				backend.mode_sense_ocs=(uint8_t)(0xa0U+backend.mode_sense_6_calls+
					backend.mode_sense_10_calls);
				cmd->status=SCSI_STATUS_CHECK_CONDITION;
				cmd->result=EIO;
				return EIO;
			}
			if(backend.hold_mode_sense){
				complete(&backend.mode_entered);
				while(wait_for_completion(&backend.mode_release))task_yield();
			}
			if(cmd->data_len!=4||cmd->cdb[4]!=4||(cmd->cdb[2]&0x3f)!=0x3f)RET(EINVAL);
			memzero(data,cmd->data_len),data[0]=3;
			data[2]=backend.write_protected?0x80:0;
			cmd->resid=0;
			return 0;
		case SCSI_OP_MODE_SENSE_10:
			backend.mode_sense_10_calls++;
			if(backend.fail_mode_sense){
				memzero(backend.mode_sense_response,sizeof(backend.mode_sense_response));
				backend.mode_sense_response[0]=UFS_UPIU_RESPONSE;
				backend.mode_sense_response[1]=(uint8_t)(backend.mode_sense_6_calls+
					backend.mode_sense_10_calls);
				backend.mode_sense_ocs=(uint8_t)(0xa0U+backend.mode_sense_6_calls+
					backend.mode_sense_10_calls);
				cmd->status=SCSI_STATUS_CHECK_CONDITION;
				cmd->result=EIO;
				return EIO;
			}
			if(cmd->data_len!=8||cmd->cdb[8]!=8||(cmd->cdb[2]&0x3f)!=0x3f)RET(EINVAL);
			memzero(data,cmd->data_len),data[0]=0,data[1]=7;
			data[3]=backend.write_protected?0x80:0;
			cmd->resid=backend.mode_sense_10_short?4:0;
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
		case SCSI_OP_MAINTENANCE_IN:
			if(!backend.rsoc_support||cmd->data_len<2U)RET(ENOTSUP);
			memzero(data,cmd->data_len);
			data[1]=3U,cmd->resid=0;
			return 0;
		default:RET(ENOTSUP);
	}
}

static scsi_host_template test_template;

static void scsi_test_template_init(void){
	test_template=qcom_ufs_scsi_template;
	test_template.name="synthetic-scsi";
	test_template.queuecommand=test_queue;
	test_template.use_10_for_ms=false;
	test_template.write_protected=NULL;
	test_template.mode_sense_snapshot=NULL;
	test_template.mode_sense_failure=NULL;
}

static int test_prepare_device(scsi_device*d){
	if(backend.prepare_fail)return EIO;
	d->ufs_info_valid=true;
	d->ufs_write_protected=backend.prepare_write_protected;
	return 0;
}

static int test_transport_write_protected(scsi_device*d,bool*protected){
	(void)d;
	if(!backend.transport_wp_known)RET(ENOTSUP);
	*protected=backend.transport_wp_report;
	return 0;
}

static scsi_host_template test_prepare_template;

static scsi_host_template test_ufs_mode_template;

static void scsi_test_mode_sense_snapshot(scsi_device*d,const scsi_command*cmd){
	(void)d;
	memcpy(backend.mode_sense_snapshot_response,backend.mode_sense_response,
		sizeof(backend.mode_sense_snapshot_response));
	backend.mode_sense_snapshot_ocs=backend.mode_sense_ocs;
	backend.mode_sense_snapshot_status=cmd->status;
	backend.mode_sense_snapshot_valid=true;
}

static void scsi_test_mode_sense_failure(scsi_device*d,const uint8_t*cdb,
	unsigned cdb_len,const uint8_t*sense,int error){
	(void)d;
	(void)sense;
	backend.mode_sense_failure_cdb_len=MIN(cdb_len,(unsigned)sizeof(backend.mode_sense_failure_cdb));
	memcpy(backend.mode_sense_failure_cdb,cdb,backend.mode_sense_failure_cdb_len);
	backend.mode_sense_failure_error=error;
	backend.mode_sense_failure_seen=true;
}

static void scsi_test_ufs_mode_template_init(void){
	/* Copy the real UFS template so the test also compiles on the parent. */
	test_ufs_mode_template=qcom_ufs_scsi_template;
	test_ufs_mode_template.name="synthetic-ufs-mode";
	test_ufs_mode_template.queuecommand=test_queue;
	test_ufs_mode_template.mode_sense_snapshot=scsi_test_mode_sense_snapshot;
	test_ufs_mode_template.mode_sense_failure=scsi_test_mode_sense_failure;
	test_ufs_mode_template.write_protected=test_transport_write_protected;
}

static void scsi_test_prepare_template_init(void){
	test_prepare_template=qcom_ufs_scsi_template;
	test_prepare_template.name="synthetic-ufs";
	test_prepare_template.queuecommand=test_queue;
	test_prepare_template.prepare_device=test_prepare_device;
}

static void scsi_test_serial(unsigned int*passed,unsigned int*failed){
	static const uint8_t spaces[]={' ',' ','U','F','S','-','1','2','3',' ',' '};
	static const uint8_t nuls[]={0,0,'U','F','S','-','4','5','6',0,0};
	static const uint8_t control[]={'U','F',1,'S'};
	static const uint8_t clean[]={'U','F','S','-','7','8','9'};
	static const struct {
		const uint8_t*data;
		size_t length;
		const char*expected;
		bool valid;
		size_t bad_offset;
		uint8_t bad_value;
	} cases[]={
		{spaces,sizeof(spaces),"UFS-123",true,0,0},
		{nuls,sizeof(nuls),"UFS-456",true,0,0},
		{control,sizeof(control),NULL,false,2,1},
		{clean,sizeof(clean),"UFS-789",true,0,0},
	};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		char serial[BOARD_SERIAL_MAX];
		size_t bad_offset=0;
		uint8_t bad_value=0;
		int r=scsi_normalize_unit_serial(cases[i].data,cases[i].length,
			serial,sizeof(serial),&bad_offset,&bad_value);
		bool good=cases[i].valid?
			!r&&!strcmp(serial,cases[i].expected):
			r==EPROTO&&bad_offset==cases[i].bad_offset&&bad_value==cases[i].bad_value;
		if(good)(*passed)++;
		else{
			(*failed)++;
			log_error("FAIL: normalize unit serial case %zu",i);
		}
	}
}

static int scsi_rescan_worker(void*argument){
	return scsi_rescan_target(argument,0,0);
}

static int scsi_rescan_write_worker(void*argument){
	gendisk*disk=argument;
	uint8_t data[BLOCK_SECTOR_SIZE]={0},token;
	int r=blk_raw_write_begin(disk,&token);
	if(r)return r;
	r=blk_write_owner(disk,0,data,sizeof(data),&token);
	blk_raw_write_end(disk,&token);
	return r;
}

struct scsi_identity_backend {
	unsigned int id;
};

static size_t scsi_vpd_descriptor(
	uint8_t*out,uint8_t code,uint8_t type,const void*data,size_t length
){
	out[0]=code,out[1]=type,out[2]=0,out[3]=(uint8_t)length;
	memcpy(out+4,data,length);
	return length+4U;
}

static int scsi_identity_queue(scsi_command *cmd)
{
	struct scsi_identity_backend *state = cmd->device->host->hostdata;
	uint8_t *data = cmd->data;
	size_t actual = 0;
	uint64_t lba;

	if (cmd->cdb[0] == SCSI_OP_INQUIRY && cmd->data_len >= 4) {
		if (!(cmd->cdb[1] & 1))
			RET(ENOTSUP);
		if (cmd->cdb[2] == 0x80) {
			if (state->id == 0x60 && cmd->device->lun == 6)
				RET(ENOTSUP);
			actual = MIN(cmd->data_len, 24U);
			memzero(data, actual);
			data[1] = 0x80, data[3] = 20;
			memcpy(data + 4, "SAME-SERIAL", 11);
		} else if (cmd->cdb[2] == 0x83 && state->id == 0x60) {
			static const uint8_t naa[] = {0x60,1,2,3,4,5,6,7};
			static const uint8_t t10[] = "T10VENDOR";
			static const uint8_t name[] = "DESIGNATOR";
			uint8_t *at = data + 4;
			if (cmd->device->lun == 2) {
				at += scsi_vpd_descriptor(at,2,1,t10,sizeof(t10)-1);
				at += scsi_vpd_descriptor(at,1,3,naa,sizeof(naa));
				at += scsi_vpd_descriptor(at,2,8,name,sizeof(name)-1);
				actual = (size_t)(at - data);
				data[1] = 0x83;
				scsi_put_be16(data + 2, (uint16_t)(actual - 4U));
			} else if (cmd->device->lun == 3) {
				actual = MIN(cmd->data_len, 12U);
				memzero(data, actual);
				data[1] = 0x83, scsi_put_be16(data + 2, 36);
			} else if (cmd->device->lun == 1 || cmd->device->lun == 4) {
				static const char ascii[] = "VENDOR  ASCII";
				at += scsi_vpd_descriptor(at,2,cmd->device->lun==1?8:1,
					ascii,sizeof(ascii)-1);
				actual = (size_t)(at - data);
				data[1] = 0x83, scsi_put_be16(data + 2, (uint16_t)(actual - 4U));
			} else if (cmd->device->lun == 6) {
				static const uint8_t long_naa[] = {0x60,9,2,3,4,5,6,7};
				size_t allocation = scsi_get_be16(cmd->cdb + 3);
				actual = MIN(allocation, 300U);
				if (actual > cmd->data_len || actual < 16U)
					RET(EINVAL);
				memzero(data, actual);
				(void)scsi_vpd_descriptor(data+4,1,3,long_naa,sizeof(long_naa));
				data[1] = 0x83, scsi_put_be16(data + 2, 296U);
			} else RET(ENOTSUP);
		} else RET(ENOTSUP);
		cmd->resid = cmd->data_len - actual;
		return 0;
	}

	if (cmd->direction != SCSI_DATA_FROM_DEVICE)
		RET(ENOTSUP);
	if (cmd->cdb[0] == SCSI_OP_READ_10)
		lba = scsi_get_be32(cmd->cdb + 2);
	else if (cmd->cdb[0] == SCSI_OP_READ_16)
		lba = scsi_get_be64(cmd->cdb + 2);
	else
		RET(ENOTSUP);
	if (cmd->data_len < 13U)
		RET(EINVAL);
	// one request may cover several sectors, each of which names itself
	for (size_t at = 0; at + 13U <= cmd->data_len; at += BLOCK_SECTOR_SIZE, lba++) {
		memset(data + at, state->id + cmd->device->lun + lba, MIN(cmd->data_len - at, BLOCK_SECTOR_SIZE));
		scsi_put_be64(data + at, lba);
		scsi_put_be32(data + at + 8, cmd->device->lun);
		data[at + 12] = (uint8_t)state->id;
	}
	cmd->resid = 0;
	return 0;
}

static const scsi_host_template identity_template = {
	.name = "synthetic-scsi-identity",
	.queuecommand = scsi_identity_queue,
};

static bool scsi_test_link(const char*path,const char*name){
	char target[FILE_PATH_MAX],value[FILE_PATH_MAX];
	size_t used;
	snprintf(target,sizeof(target),"/dev/%s",name);
	selftest_wait_loop_state("SCSI symlink matches its disk","path=%s target=%s matches=0",path,target){
		if(!devfs_readlink(path,value,sizeof(value),&used)&&used<sizeof(value)){
			value[used]=0;
			if(!strcmp(value,target))return true;
		}
		task_msleep(50);
	}
}

static int scsi_identity_read(gendisk *disk, off_t offset, uint64_t lba)
{
	scsi_device *device = disk->private;
	struct scsi_identity_backend *state = device->host->hostdata;
	file node={
		.type=FILE_BLOCK,
		.rdev=disk->dev,
		.flags=FILE_READ,
	};
	uint8_t data[BLOCK_SECTOR_SIZE];
	size_t received = 0;
	int r;

	r = devfs_bind(&node);
	if (r)
		return r;
	if (node.private != disk) {
		r = EIO;
	} else {
		node.pos = offset;
		r = node.ops->read(&node, data, sizeof(data), &received, NULL);
		if(
			!r&&(received!=sizeof(data)||scsi_get_be32(data+8)!=device->lun||
			scsi_get_be64(data)!=lba||data[12]!=(uint8_t)state->id)
		)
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
	static device controller;
	static device usb_controller;
	static fdt tree;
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
	memzero(&controller, sizeof(controller));
	memzero(&usb_controller, sizeof(usb_controller));
	strlcpy(controller.id, "ufshc@1d84000", sizeof(controller.id));
	if ((tree = malloc(4096)) && !fdt_create_empty_tree(tree, 4096)) {
		int soc = fdt_add_subnode(tree, 0, "soc");
		int usb = soc < 0 ? -1 : fdt_add_subnode(tree, soc, "usb@a600000");
		int ufs = soc < 0 ? -1 : fdt_add_subnode(tree, soc, "ufshc@1d84000");

		if (ufs >= 0) {
			controller.of.fdt = &tree;
			controller.of.node = ufs;
			hosts[0].dev = &controller;
		}
		if (usb >= 0) {
			usb_controller.of.fdt = &tree;
			usb_controller.of.node = of_path_offset(tree, "/soc/usb@a600000");
			hosts[1].dev = &usb_controller;
			scsi_host_set_usb_path(&hosts[1], "2.3", 1, 0);
		}
	}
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
		identity_check(
			scsi_identity_read(&units[i].disk,0,0)==0,
			"bind a SCSI node to its own host and LUN before reading"
		);
	}
	identity_check(
		units[0].disk.dev!=units[1].disk.dev&&units[0].disk.dev!=units[2].disk.dev&&units[1].disk.dev!=units[2].disk.dev,
		"keep disk and ROM identities distinct across SCSI hosts"
	);
	identity_check(
		units[0].disk.identity &&
		!strcmp(units[0].disk.identity->controller, "soc/1d84000.ufshc") &&
		!strcmp(units[0].disk.identity->path,
			"platform-1d84000.ufshc-scsi-0:0:0:0"),
		"name platform controllers with the Linux unit-address and parent path"
	);
	identity_check(
		units[1].disk.identity && !strcmp(units[1].disk.identity->path,
			"platform-a600000.usb-usb-0:2.3:1.0-scsi-0:0:0:0") &&
		scsi_test_link("disk/by-path/platform-a600000.usb-usb-0:2.3:1.0-scsi-0:0:0:0",
			units[1].disk.name),
		"publish the complete OF platform USB by-path without the at-address suffix"
	);
	saved_dev = units[0].disk.dev;
	memcpy(saved_name, units[0].disk.name, sizeof(saved_name));
	identity_check(
		scsi_disk_add(&units[0])==EEXIST&&units[0].disk.dev==saved_dev&&!strcmp(units[0].disk.name,saved_name),
		"preserve a published SCSI identity on duplicate registration"
	);
	units[0].disk.dev = saved_dev;
	memcpy(units[0].disk.name, saved_name, sizeof(saved_name));
	for (unsigned int i = 0; i < 2; i++) {
		for (unsigned int j = 0; j < ARRAY_SIZE(partitions); j++) {
			gendisk *partition;
			int r;

			r=blk_partition_add(&units[i].disk,partitions[j],starts[j],16,NULL,NULL);
			identity_check(!r, "publish legacy and extended SCSI partitions");
			if (!r) {
				partition = units[i].disk.partitions[partitions[j]];
				identity_check(
					scsi_identity_read(partition,BLOCK_SECTOR_SIZE,starts[j]+1)==0,
					"route each partition through its own disk and start offset"
				);
			}
		}
	}
cleanup:
	while (added)
		identity_check(scsi_disk_remove(&units[--added])==0,"unpublish synthetic SCSI identities and partitions");
	free(tree);
	tree = NULL;
	#undef identity_check
}

static void scsi_test_vpd(unsigned int *passed, unsigned int *failed)
{
	static scsi_host host;
	static scsi_device units[7];
	static struct scsi_identity_backend state;
	static const char *vendors[] = {
		"VENDOR01", "VENDOR02", "VPD     ", "TRUNC   ", "ASCII", " USB  Co", "LONGVPD"
	};
	uint8_t buffer[512], cdb[6] = {SCSI_OP_INQUIRY, 1, 0x80, 0, 0, 0};
	size_t actual = 0;
	unsigned int added = 0;
	#define vpd_check(c, w) do { \
		if (c) { \
			(*passed)++; \
		} else { \
			(*failed)++; \
			log_error("FAIL: %s", w); \
		} \
	} while (0)

	memzero(&host, sizeof(host));
	memzero(units, sizeof(units));
	memzero(&state, sizeof(state));
	state.id = 0x60;
	host.hostdata = &state, host.template = &identity_template;
	host.online = true, host.max_sectors = 8;
	mutex_init(&host.lock, "scsi-vpd");
	for (unsigned int i = 0; i < ARRAY_SIZE(units); i++) {
		units[i].host = &host;
		units[i].lun = i;
		units[i].type = SCSI_TYPE_DISK;
		units[i].online = true;
		units[i].logical_blocks = 128;
		units[i].sector_size = BLOCK_SECTOR_SIZE;
		strlcpy(units[i].vendor, vendors[i], sizeof(units[i].vendor));
		strlcpy(units[i].model, "MODEL", sizeof(units[i].model));
		if (i == 5) {
			strlcpy(host.usb_serial, " SER  IAL ", sizeof(host.usb_serial));
			strlcpy(units[i].model, " Model   Space ", sizeof(units[i].model));
		}
		if (i == 6)
			host.usb_serial[0] = 0;
		if (scsi_disk_add(&units[i])) {
			vpd_check(false, "publish a disk backed by short VPD replies");
			goto cleanup;
		}
		added++;
	}
	vpd_check(units[0].disk.identity && units[1].disk.identity,
		"retain identities from short VPD page 0x80 replies");
	vpd_check(units[0].disk.identity && units[1].disk.identity &&
		units[0].disk.identity->scsi_id[0] == 'S' &&
		!strcmp(units[0].disk.identity->scsi_id + 1, "VENDOR01MODEL           SAME-SERIAL") &&
		strcmp(units[0].disk.identity->scsi_id, units[1].disk.identity->scsi_id),
		"include vendor and model in the page 0x80 scsi_id fallback");
	vpd_check(units[2].disk.identity &&
		!strcmp(units[2].disk.identity->scsi_id, "36001020304050607") &&
		!strcmp(units[2].disk.identity->designator, "DESIGNATOR") &&
		units[2].disk.identity->scsi_valid &&
		units[2].disk.identity->scsi_target == 0 &&
		units[2].disk.identity->scsi_lun == 2,
		"select the udev page 0x83 NAA identifier over lower-priority descriptors");
	vpd_check(scsi_test_link("disk/by-id/scsi-SVENDOR01MODEL_SAME-SERIAL", units[0].disk.name),
		"normalize padded page 0x80 vendor and model in the final SCSI by-id link");
	vpd_check(scsi_test_link("disk/by-id/scsi-SVENDOR02MODEL_SAME-SERIAL", units[1].disk.name),
		"retain page 0x80 by-id when page 0x83 has only a name-string descriptor");
	vpd_check(scsi_test_link("disk/by-id/scsi-1VENDOR_ASCII", units[4].disk.name),
		"collapse repeated whitespace from an ASCII page 0x83 descriptor");
	vpd_check(scsi_test_link("disk/by-id/usb-USB_Co_Model_Space_SER_IAL-0:5",
		units[5].disk.name),
		"trim and collapse whitespace in USB vendor, model and serial by-id components");
	vpd_check(units[6].disk.identity &&
		!strcmp(units[6].disk.identity->scsi_id, "36009020304050607") &&
		!strcmp(units[6].disk.identity->designator, "naa.6009020304050607") &&
		scsi_test_link("disk/by-id/scsi-36009020304050607", units[6].disk.name),
		"keep complete NAA identifiers and by-id from an allocation-truncated VPD page");
	vpd_check(scsi_inquiry_vpd(&units[6], 0x83, buffer, 255U, &actual) == 0 && actual == 255U,
		"accept a full allocation prefix of a longer VPD page");
	vpd_check(scsi_inquiry_vpd(&units[6], 0x83, buffer, sizeof(buffer), &actual) == 0 && actual == 300U,
		"send the two-byte VPD allocation length when reading a complete long page");
	vpd_check(scsi_inquiry_vpd(&units[0], 0x80, buffer, sizeof(buffer), &actual) == 0 &&
		actual == 24, "accept a normal short VPD page transfer");
	cdb[4] = 255U;
	vpd_check(scsi_execute(&units[0], cdb, sizeof(cdb), SCSI_DATA_FROM_DEVICE,
		buffer, sizeof(buffer), NULL) == EIO,
		"keep the generic SCSI residue check for ordinary callers");
	vpd_check(scsi_inquiry_vpd(&units[2], 0x83, buffer, sizeof(buffer), &actual) == 0 &&
		actual > 4, "accept a short page 0x83 descriptor list");
	vpd_check(scsi_inquiry_vpd(&units[3], 0x83, buffer, sizeof(buffer), &actual) == EPROTO,
		"reject a VPD page truncated below its declared length");
	vpd_check(scsi_inquiry_vpd(&units[0], 0x84, buffer, sizeof(buffer), &actual) != 0,
		"reject an unsupported VPD page");
cleanup:
	while (added)
		vpd_check(scsi_disk_remove(&units[--added]) == 0,
			"unpublish VPD identity test disks");
	#undef vpd_check
}

static void scsi_test_host_number(unsigned int *passed, unsigned int *failed)
{
	device parent = {0};
	scsi_host *first, *second, *reused;
	first = scsi_host_alloc(&test_template, 0);
	second = scsi_host_alloc(&test_template, 0);
	reused = scsi_host_alloc(&test_template, 0);
	if (!first || !second || !reused ||
			scsi_add_host(first, &parent) || scsi_add_host(second, &parent)) {
		(*failed)++;
		log_error("FAIL: allocate hosts under one controller");
		goto out;
	}
	if (first->local_no == 0 && second->local_no == 1 &&
			scsi_remove_host(first) == 0 && !scsi_add_host(reused, &parent) &&
			reused->local_no == 0)
		(*passed)++;
	else {
		(*failed)++;
		log_error("FAIL: reuse a controller-local SCSI host number");
	}
out:
	if (first && first->registered)
		(void)scsi_remove_host(first);
	if (second && second->registered)
		(void)scsi_remove_host(second);
	if (reused && reused->registered)
		(void)scsi_remove_host(reused);
	if (first)
		scsi_host_free(first);
	if (second)
		scsi_host_free(second);
	if (reused)
		scsi_host_free(reused);
}

#ifdef CONFIG_FULL_SELFTEST
static void scsi_test_invalid_scan(
	unsigned int *passed,unsigned int *failed
){
	static scsi_host invalid_host={.max_id=2,.max_lun=1};
	static const struct{
		scsi_host*host;
		unsigned target,lun;
	}cases[]={
		{NULL,0,0},{&invalid_host,2,0},{&invalid_host,0,1},
	};
	scsi_device*device=(scsi_device*)(uintptr_t)1;
	unsigned before=scsi_test_scan_state_allocations(),allocations=0;
	bool ok=true;

	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		int r=scsi_scan_target(cases[i].host,cases[i].target,
			cases[i].lun,&device);
		allocations=scsi_test_scan_state_allocations()-before;
		if(r!=EINVAL||device)ok=false;
		if(allocations)ok=false;
	}
	if(ok)(*passed)++;
	else{
		(*failed)++;
		log_error("FAIL: reject invalid scans without allocating state");
	}
}
#endif

static int scsi_selftest(void){
	static bool ran;
	static int result;
	scsi_host*h;
	scsi_device*d,*absent,*boot=NULL;
	gendisk*partition=NULL;
	static uint8_t in[BLOCK_SECTOR_SIZE],out[BLOCK_SECTOR_SIZE],cdb[6];
	uint64_t blocks;
	uint32_t size,physical;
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
	scsi_test_template_init();
	log_debug("=== SCSI self test start ===");
	h=scsi_host_alloc(&test_template,0);
	check(h!=NULL,"allocate host");
	if(!h)goto done;
	h->max_id=2,h->max_lun=1,h->max_sectors=8;
	check(scsi_add_host(h,NULL)==0,"register host");
#ifdef CONFIG_FULL_SELFTEST
	{
		scsi_device *scan_out = (scsi_device *)(uintptr_t)1;
		unsigned int live_states, live_inquiries;
		int scan_result;
		bool buffers_released;

		scsi_test_fail_next_scan_lock(h);
		scan_result = scsi_scan_target(h, 1, 0, &scan_out);
		live_states = scsi_test_scan_live_states(h);
		live_inquiries = scsi_test_scan_live_inquiries(h);
		buffers_released = scan_result == EINTR && !scan_out && !live_states &&
			!live_inquiries;
		check(buffers_released, "free scan buffers on lock failure");
	}
#endif
	backend.physical_block_exp=3;
	check(scsi_scan_host(h)==0&&h->device_count==1,"scan one present target");
	d=scsi_device_lookup(h,0,0),absent=scsi_device_lookup(h,1,0);
	check(d&&d->sector_size==BLOCK_SECTOR_SIZE&&d->logical_blocks==TEST_BLOCKS&&
		d->physical_block_size==4096U&&d->disk.physical_block_size==4096U,
		"read inquiry and capacity");
	backend.physical_block_exp=0;
	check(d&&scsi_read_capacity(d,&blocks,&size,&physical)==0&&blocks==TEST_BLOCKS&&
		size==BLOCK_SECTOR_SIZE&&physical==BLOCK_SECTOR_SIZE,
		"READ CAPACITY(16) physical block exponent");
	backend.physical_block_exp=3;
	check(d&&scsi_read_capacity(d,&blocks,&size,&physical)==0&&blocks==TEST_BLOCKS&&
		size==BLOCK_SECTOR_SIZE&&physical==4096U,
		"READ CAPACITY(16) derives physical block size");
	backend.fail_rc16=true;
	check(d&&scsi_read_capacity(d,&blocks,&size,&physical)==0&&blocks==TEST_BLOCKS&&
		size==BLOCK_SECTOR_SIZE&&physical==BLOCK_SECTOR_SIZE,
		"fall back to logical block size without READ CAPACITY(16)");
	backend.fail_rc16=false;
	{
		uint8_t saved_level=d->scsi_level;
		backend.large_capacity=true,backend.rc16_calls=0;
		d->scsi_level=SCSI_LEVEL_2;
		check(d&&scsi_read_capacity(d,&blocks,&size,&physical)==0&&
			blocks==(uint64_t)UINT32_MAX+17U&&backend.rc16_calls==1,
			"READ CAPACITY(10) saturation always uses READ CAPACITY(16)");
		backend.fail_rc16=true,backend.rc16_calls=0;
		check(d&&scsi_read_capacity(d,&blocks,&size,&physical)==ENOTSUP&&
			backend.rc16_calls==1,
			"propagate a failed READ CAPACITY(16) for a saturated disk");
		backend.fail_rc16=false,backend.large_capacity=false;
		d->scsi_level=saved_level;
	}
	check(!absent,"ignore absent target");
	backend.vpd_b0=true,backend.vpd_b2=true,backend.lbpu=false;
	backend.unmap_blocks=8,backend.unmap_granularity=2;
	backend.rsoc_support=true;
	check(scsi_probe_discard(d)==ENOTSUP,
		"do not publish discard when VPD B2 lacks LBPU");
	check(d->discard_supported==false,
		"keep UNMAP unavailable after an explicit LBPU=0 response");
	backend.vpd_b2=false;
	check(scsi_probe_discard(d)==0&&d->discard_supported,
		"fallback to RSOC only when VPD B2 is unavailable");
	backend.lbpu=true;
	backend.vpd_b2=true;
	check(scsi_probe_discard(d)==0&&d->discard_supported&&
		d->discard_max_blocks==8&&d->discard_granularity==2,
		"publish discard only from LBPU-capable VPD B2");
	backend.lbprz=true;
	check(scsi_probe_discard(d)==0&&d->discard_zeroes,
		"read the LBPRZ zero guarantee from READ CAPACITY(16)");
	backend.lbprz=false;
	check(scsi_probe_discard(d)==0&&!d->discard_zeroes,
		"clear the zero guarantee when LBPRZ is not advertised");
	{
		uint64_t saved_blocks=d->logical_blocks;
		uint8_t saved_level=d->scsi_level;
		backend.large_capacity=true,backend.lbprz=true,backend.rc16_calls=0;
		d->logical_blocks=(uint64_t)UINT32_MAX+1U,d->scsi_level=SCSI_LEVEL_2;
		check(scsi_probe_discard(d)==0&&d->discard_zeroes&&backend.rc16_calls==1,
			"probe discard zeroes with RC16 on a saturated old-level disk");
		backend.large_capacity=false,backend.lbprz=false;
		d->logical_blocks=saved_blocks,d->scsi_level=saved_level;
	}
	backend.unmap_calls=0;
	memzero(backend.unmap_parameter,sizeof(backend.unmap_parameter));
	check(scsi_unmap(d,1,2)==0&&backend.unmap_calls==1&&
		scsi_get_be16(backend.unmap_parameter)==22U&&
		scsi_get_be16(backend.unmap_parameter+2)==16U&&
		scsi_get_be64(backend.unmap_parameter+8)==1U&&
		scsi_get_be32(backend.unmap_parameter+16)==2U,
		"send a spec-sized UNMAP parameter list and descriptor");
	h->allow_boot_luns=true;
	uint8_t report_luns[12]={SCSI_OP_REPORT_LUNS};
	check(d&&scsi_execute(d,report_luns,sizeof(report_luns),SCSI_DATA_FROM_DEVICE,
		out,sizeof(out),NULL)==ENOTSUP,"fixture rejects REPORT LUNS");
	check(scsi_scan_target(h,0,SCSI_WLUN_BOOT_FIRST,&boot)==0&&boot&&
		boot->boot_lun&&boot->disk.read_only,
		"scan a boot well-known LUN as a read-only block device");
	scsi_device_put(boot),boot=NULL;
	check(scsi_scan_host(h)==0&&h->device_count==2,"fallback scan publishes the boot LUN");
	boot=scsi_device_lookup(h,0,SCSI_WLUN_BOOT_FIRST);
	check(boot&&blk_write(&boot->disk,0,out,sizeof(out))==EROFS,
		"a boot well-known LUN rejects ordinary block writes");
	scsi_device_put(boot);
	check(scsi_remove_target(h,0,SCSI_WLUN_BOOT_FIRST)==0&&
		scsi_rescan_host(h)==0,"fallback rescan rediscovers a removed boot LUN");
	boot=scsi_device_lookup(h,0,SCSI_WLUN_BOOT_FIRST);
	check(boot&&boot->disk.read_only,"rediscovered boot LUN stays read-only");
	if(d){
		check(blk_partition_add(&d->disk,0,0,4,"scsi-part",NULL)==0,
			"publish a partition before policy rescans");
		partition=d->disk.partitions[0];
		for(size_t i=0;i<sizeof(in);i++)in[i]=(uint8_t)(i^0xa5);
		memzero(out,sizeof(out));
		check(blk_write(&d->disk,3,in,sizeof(in))==0,"write through block layer");
		check(blk_read(&d->disk,3,out,sizeof(out))==0&&!memcmp(in,out,sizeof(in)),"read through block layer");
		check(blk_flush(&d->disk)==0,"synchronize cache");
		backend.large_capacity=true;
		check(scsi_read_capacity(d,&blocks,&size,&physical)==0&&
			blocks==UINT32_MAX+17ULL&&size==BLOCK_SECTOR_SIZE&&physical==4096U,
			"READ CAPACITY(16) fallback");
		backend.large_capacity=false,backend.fail_io=true;
		check(blk_read(&d->disk,0,out,sizeof(out))==EIO,"propagate transport error");
		backend.fail_io=false;
		backend.write_protected=true;
		{
			task*rescan_task,*write_task;
			int rescan_result=0,write_result=0;
			completion_init(&backend.mode_entered,"scsi-rescan-mode-entered");
			completion_init(&backend.mode_release,"scsi-rescan-mode-release");
			backend.hold_mode_sense=true;
			rescan_task=task_create_kernel_ex("scsi-rescan",scsi_rescan_worker,
				h,TASK_PRIORITY_DEFAULT,false);
			if(rescan_task&&task_start(rescan_task)==0){
				check(selftest_wait_completion(&backend.mode_entered)==0,
					"rescan blocks before MODE SENSE publication");
				write_task=task_create_kernel_ex("scsi-rescan-write",
					scsi_rescan_write_worker,&d->disk,TASK_PRIORITY_DEFAULT,false);
				if(write_task&&task_start(write_task)==0){
					task_msleep(20);
					complete_all(&backend.mode_release);
					check(task_join(write_task,&write_result)==0&&write_result==EROFS,
						"raw write waits for rescan and honors write protection");
				}else{
					complete_all(&backend.mode_release);
					check(false,"start the raw writer during SCSI rescan");
				}
				check(task_join(rescan_task,&rescan_result)==0&&!rescan_result,
					"complete the blocked rescan");
			}else check(false,"start the blocked SCSI rescan");
			backend.hold_mode_sense=false;
		}
		check(scsi_rescan_target(h,0,0)==0&&d->write_protected&&
			d->write_protected_known&&d->disk.read_only&&
			d->disk.hardware_read_only&&partition&&partition->read_only&&
			partition->hardware_read_only,
			"rescan reports a write-protected LUN");
		check(blk_write(&d->disk,0,in,sizeof(in))==EROFS,
			"a write-protected LUN rejects writes");
		check(partition&&blk_write(partition,0,in,sizeof(in))==EROFS,
			"a rescan propagates write protection to existing partitions");
		backend.write_protected=false;
		check(scsi_rescan_target(h,0,0)==0&&!d->write_protected&&
			d->write_protected_known&&!d->disk.read_only&&
			!d->disk.hardware_read_only&&partition&&!partition->read_only,
			"rescan clears a removed write-protection report");
		backend.fail_mode_sense=true;
		check(scsi_rescan_target(h,0,0)==EIO&&d->write_protected&&
			!d->write_protected_known&&d->disk.read_only&&
			partition&&partition->read_only,
			"a failed MODE SENSE is unknown state and denies writes");
		check(blk_write(&d->disk,0,in,sizeof(in))==EROFS,
			"unknown mode-sense state rejects writes");
		backend.fail_mode_sense=false;
		backend.fail_mode_sense_6_only=true;
		backend.mode_sense_6_calls=0;
		backend.mode_sense_10_calls=0;
		check(scsi_rescan_target(h,0,0)==0&&!d->write_protected&&
			d->write_protected_known&&!d->disk.read_only&&
			partition&&!partition->read_only&&
			backend.mode_sense_6_calls==1&&backend.mode_sense_10_calls==1,
			"MODE SENSE(10) fallback keeps a writable LUN known");
		backend.fail_mode_sense_6_only=false;
		backend.fail_mode_sense_6_only=true;
		backend.mode_sense_10_short=true;
		check(scsi_rescan_target(h,0,0)==EPROTO&&d->write_protected&&
			!d->write_protected_known&&d->disk.read_only,
			"a short MODE SENSE(10) response fails closed");
		check(blk_write(&d->disk,0,in,sizeof(in))==EROFS,
			"a short MODE SENSE(10) response rejects writes");
		backend.mode_sense_10_short=false;
		backend.fail_mode_sense_6_only=false;
		backend.fail_mode_sense=false;
		check(scsi_rescan_target(h,0,0)==0&&!d->write_protected&&
			d->write_protected_known&&!d->disk.read_only&&
			partition&&!partition->read_only,
			"a later successful MODE SENSE restores known writable state");
		check(blk_write(&d->disk,0,in,sizeof(in))==0,
			"a LUN without write protection accepts writes again");
		check(scsi_execute(d,cdb,0,SCSI_DATA_NONE,NULL,0,NULL)==EINVAL,"reject malformed command");
	}
	{
		scsi_test_prepare_template_init();
		scsi_host*uh=scsi_host_alloc(&test_prepare_template,0);
		scsi_device*ud=NULL;
		if(uh){
			uh->max_id=1,uh->max_lun=1;
			backend.prepare_fail=false,backend.prepare_write_protected=true;
			check(scsi_add_host(uh,NULL)==0,
				"register the synthetic UFS descriptor host");
			check(scsi_scan_target(uh,0,0,&ud)==0&&ud&&
				ud->ufs_info_valid&&ud->write_protected&&
				ud->disk.read_only,
				"publish a protected UFS descriptor target");
			backend.prepare_fail=true;
			check(scsi_rescan_target(uh,0,0)==EIO&&ud&&
				ud->ufs_info_valid&&ud->write_protected&&
				ud->disk.read_only,
				"preserve a known UFS write protect when descriptor read fails");
			backend.prepare_fail=false,backend.prepare_write_protected=false;
			check(scsi_rescan_target(uh,0,0)==0&&ud&&
				ud->ufs_info_valid&&!ud->write_protected&&
				!ud->disk.read_only,
				"clear the warning after a successful unprotected UFS rescan");
			if(ud)scsi_device_put(ud);
			(void)scsi_remove_host(uh);
			scsi_host_free(uh);
		}else check(false,"allocate the synthetic UFS descriptor host");
	}
	{
		scsi_test_ufs_mode_template_init();
		scsi_host*uh=scsi_host_alloc(&test_ufs_mode_template,0);
		scsi_device*ud=NULL;
		if(uh){
			uh->max_id=1,uh->max_lun=1;
			backend.fail_mode_sense=false;
			backend.fail_mode_sense_6_only=true;
			backend.transport_wp_known=false;
			backend.mode_sense_6_calls=0;
			backend.mode_sense_10_calls=0;
			check(scsi_add_host(uh,NULL)==0,
				"register the UFS MODE SENSE ordering host");
			check(scsi_scan_target(uh,0,0,&ud)==0&&ud&&
				!ud->write_protected&&ud->write_protected_known&&
				backend.mode_sense_10_calls==1&&backend.mode_sense_6_calls==0,
				"UFS hosts use MODE SENSE(10) before the rejected six-byte form");
			backend.fail_mode_sense=true;
			backend.mode_sense_6_calls=0;
			backend.mode_sense_10_calls=0;
			backend.mode_sense_snapshot_valid=false;
			backend.mode_sense_failure_seen=false;
			check(scsi_mode_sense_write_protected(ud,&backend.transport_wp)==EIO&&
				backend.mode_sense_snapshot_valid&&
				backend.mode_sense_snapshot_response[1]==2&&
				backend.mode_sense_snapshot_ocs==0xa2&&
				backend.mode_sense_snapshot_status==SCSI_STATUS_CHECK_CONDITION&&
				backend.mode_sense_failure_seen&&backend.mode_sense_failure_error==EIO&&
				backend.mode_sense_failure_cdb_len==6&&
				backend.mode_sense_failure_cdb[0]==SCSI_OP_MODE_SENSE_6
				,"snapshot the final failed MODE SENSE UPIU, OCS and status");
			backend.transport_wp_known=true;
			backend.transport_wp_report=true;
			backend.transport_wp=false;
			backend.mode_sense_6_calls=0;
			backend.mode_sense_10_calls=0;
			check(scsi_mode_sense_write_protected(ud,&backend.transport_wp)==0&&
				backend.transport_wp&&backend.mode_sense_6_calls==1&&
				backend.mode_sense_10_calls==1,
				"transport write-protection callback supplies known protected state");
			backend.transport_wp_known=false;
			backend.transport_wp=false;
			backend.transport_wp_report=false;
			backend.fail_mode_sense=false;
			if(ud)scsi_device_put(ud);
			(void)scsi_remove_host(uh);
			scsi_host_free(uh);
		}else check(false,"allocate the UFS MODE SENSE ordering host");
	}
	check(backend.commands>=8,"commands reached host transport");
	scsi_device_put(boot),boot=NULL;
	check(scsi_host_busy(h)&&h->online&&d->online,"asking whether a host is busy leaves its disks online");
	check(scsi_remove_host(h)==EBUSY&&!h->online&&!d->online,"hardware that is gone goes offline while its disk is in use");
	scsi_device_put(d),d=NULL;
	check(!scsi_host_busy(h),"a host nothing uses is not busy");
	check(scsi_remove_host(h)==0&&!h->registered&&!h->devices,"remove host and unpublish discovered disks");
	scsi_host_free(h),h=NULL;
	scsi_test_identity(&passed, &failed);
	scsi_test_vpd(&passed, &failed);
	scsi_test_serial(&passed, &failed);
	scsi_test_host_number(&passed, &failed);
#ifdef CONFIG_FULL_SELFTEST
	scsi_test_invalid_scan(&passed,&failed);
#endif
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
