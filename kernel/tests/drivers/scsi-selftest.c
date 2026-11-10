/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synthetic SCSI midlayer test
 */

#define TAG "scsi-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<libfdt.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdio.h>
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
	memset(data, state->id + cmd->device->lun + lba, cmd->data_len);
	scsi_put_be64(data, lba);
	scsi_put_be32(data + 8, cmd->device->lun);
	data[12] = (uint8_t)state->id;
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
			usb_controller.of.node = fdt_path_offset(tree, "/soc/usb@a600000");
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
	scsi_test_vpd(&passed, &failed);
	scsi_test_host_number(&passed, &failed);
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
