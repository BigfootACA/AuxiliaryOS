/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synchronous SCSI midlayer
 */

#ifndef _KERNEL_SCSI_H
#define _KERNEL_SCSI_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/storage/block.h>
#include<kernel/core/driver.h>
#ifdef __cplusplus
extern "C"{
#endif

#define SCSI_MAX_CDB_SIZE 16
#define SCSI_SENSE_SIZE 32
#define SCSI_FIXED_SENSE_SIZE 18
#define SCSI_DISK_MAJOR 8
#define SCSI_MAX_TARGETS 256
#define SCSI_MAX_LUNS 32

#define SCSI_OP_TEST_UNIT_READY     0x00
#define SCSI_OP_REQUEST_SENSE       0x03
#define SCSI_OP_INQUIRY             0x12
#define SCSI_OP_READ_CAPACITY_10    0x25
#define SCSI_OP_READ_12             0xa8
#define SCSI_OP_READ_10             0x28
#define SCSI_OP_WRITE_10            0x2a
#define SCSI_OP_MODE_SENSE_6        0x1a
#define SCSI_OP_MODE_SENSE_10       0x5a
#define SCSI_OP_START_STOP_UNIT     0x1b
#define SCSI_OP_PREVENT_ALLOW       0x1e
#define SCSI_OP_READ_TOC            0x43
#define SCSI_OP_GET_CONFIGURATION   0x46
#define SCSI_OP_SYNCHRONIZE_CACHE   0x35
#define SCSI_OP_UNMAP               0x42
#define SCSI_OP_READ_16             0x88
#define SCSI_OP_WRITE_16            0x8a
#define SCSI_OP_SERVICE_ACTION_IN   0x9e
#define SCSI_OP_REPORT_LUNS         0xa0
#define SCSI_OP_MAINTENANCE_IN      0xa3
#define SCSI_MI_REPORT_SUPPORTED_OPCODES 0x0c
#define SCSI_SAI_READ_CAPACITY_16   0x10
#define SCSI_WLUN_BOOT_FIRST        0xb0U
#define SCSI_WLUN_BOOT_LAST         0xb7U
#define SCSI_WLUN_RPMB              0xc4U
#define SCSI_WLUN_BOOT_MASK(_lun) \
	(UINT64_C(1) << (32U + ((_lun) - SCSI_WLUN_BOOT_FIRST)))

#define SCSI_RW_FUA BIT(3)

#define SCSI_STATUS_GOOD                 0x00U
#define SCSI_STATUS_CHECK_CONDITION      0x02U
#define SCSI_STATUS_BUSY                 0x08U
#define SCSI_STATUS_RESERVATION_CONFLICT 0x18U

#define SCSI_TYPE_DISK 0x00
#define SCSI_TYPE_TAPE 0x01
#define SCSI_TYPE_ROM  0x05
#define SCSI_TYPE_NO_DEVICE 0x1f

/* Linux-compatible levels derived from INQUIRY byte 2 and response format. */
#define SCSI_LEVEL_UNKNOWN 0U
#define SCSI_LEVEL_1       1U
#define SCSI_LEVEL_1_CCS   2U
#define SCSI_LEVEL_2       3U
#define SCSI_LEVEL_3       4U
#define SCSI_LEVEL_SPC_2   5U

typedef struct scsi_host scsi_host;
typedef struct scsi_device scsi_device;
typedef struct scsi_command scsi_command;
typedef struct scsi_host_template scsi_host_template;

typedef enum scsi_data_direction{
	SCSI_DATA_NONE,
	SCSI_DATA_TO_DEVICE,
	SCSI_DATA_FROM_DEVICE,
}scsi_data_direction;

struct scsi_command{
	scsi_device*device;
	uint8_t cdb[SCSI_MAX_CDB_SIZE];
	unsigned cdb_len;
	void*data;
	size_t data_len;
	size_t resid;
	uint32_t timeout_ms;
	scsi_data_direction direction;
	uint8_t sense[SCSI_SENSE_SIZE];
	size_t sense_len;
	// the target's status byte, set by a host without autosense: CHECK CONDITION then has the core ask for the sense
	uint8_t status;
	int result;
	const blk_crypto_key*crypt_key;
	blk_crypto_keyslot*crypt_keyslot;
	uint64_t crypt_dun[BLK_CRYPTO_DUN_ARRAY_SIZE];
};

/* The template carries a transport snapshot callback in this tree. */
#define SCSI_HAS_MODE_SENSE_SNAPSHOT 1
typedef struct scsi_result{
	uint8_t status;
	size_t transferred;
	size_t sense_len;
}scsi_result;
struct scsi_host_template{
	/* UFS requires MODE SENSE(10), while older transports use (6) first. */
	bool use_10_for_ms;
	/* Optional transport query after both MODE SENSE forms fail. */
	int(*write_protected)(scsi_device*device,bool*protected);
	/* Save transport state before another command can replace a failed response. */
	void(*mode_sense_snapshot)(scsi_device*device,const scsi_command*command);
	/* Emit transport-specific diagnostics for a final MODE SENSE failure. */
	void(*mode_sense_failure)(scsi_device*device,const uint8_t*cdb,
		unsigned cdb_len,const uint8_t*sense,int error);
	const char*name;
	bool supports_readonly_passthru;
	uint32_t timeout_ms;
	uint32_t timeout_max_ms;
	int(*queuecommand)(scsi_command*command);
	int(*host_reset)(scsi_host*host);
	/* Optional controller-specific facts, queried after discovery. */
	int(*prepare_device)(scsi_device*device);
	/* Restricted UFS boot-LUN attribute access; NULL means unsupported. */
	int(*boot_lun_read)(scsi_host*host,uint8_t*value);
	int(*boot_lun_write)(scsi_host*host,uint8_t value);
};

struct scsi_host{
	const scsi_host_template*template;
	device*dev;
	void*hostdata;
	unsigned host_no;
	unsigned local_no;
	unsigned max_id;
	unsigned max_lun;
	unsigned max_sectors;
	char disk_path[FILE_PATH_MAX];
	char disk_controller[FILE_PATH_MAX];
	char usb_serial[80];
	char usb_vendor[32];
	char usb_product[64];
	uint8_t usb_revision;
	blk_crypto_profile*crypto_profile;
	blk_readonly_policy*readonly_policy;
	unsigned device_count;
	mutex lock;
	mutex scan_lock;
	bool registered;
	bool online;
	bool allocated;
	bool allow_boot_luns;
	scsi_device*devices;
	scsi_host*next;
};

struct scsi_device{
	scsi_host*host;
	unsigned target;
	unsigned lun;
	uint8_t type;
	uint8_t scsi_level;
	bool removable;
	bool inquiry_protect;
	bool write_protected;
	bool write_protected_known;
	bool boot_lun;
	bool ufs_info_valid;
	bool ufs_boot_enabled;
	bool ufs_write_protected;
	uint8_t ufs_boot_lun;
	uint32_t ufs_device_descriptor_crc;
	uint32_t ufs_unit_descriptor_crc;
	bool discard_supported;
	bool discard_zeroes;
	bool lbpme;
	uint32_t discard_max_blocks;
	uint32_t discard_granularity;
	bool online;
	char vendor[9];
	char model[17];
	char revision[5];
	uint64_t logical_blocks;
	uint32_t sector_size;
	uint32_t physical_block_size;
	request_queue queue;
	gendisk disk;
	void*private;
	spinlock ref_lock;
	unsigned users;
	bool removing;
	scsi_device*next;
};

extern scsi_host*scsi_host_alloc(const scsi_host_template*template,size_t private_size);
extern void scsi_host_free(scsi_host*host);
extern int scsi_add_host(scsi_host*host,device*dev);
extern void scsi_host_set_usb_path(
	scsi_host*host,const char*ports,unsigned config,unsigned interface
);
/* Writes out what the volumes on the host's disks still hold, while I/O passes. */
extern void scsi_flush_host(scsi_host*host);
/* Whether anything still has one of the host's devices open or mounted. */
extern bool scsi_host_busy(scsi_host*host);
/*
 * EBUSY means a published disk still has open or in-flight users; its disks
 * are offline by then. An unbind that may be refused asks scsi_host_busy first.
 */
extern int scsi_remove_host(scsi_host*host);
/*
 * For a remove that cannot fail, as a bus's is, after scsi_remove_host
 * said EBUSY: removed again in a while until its users have gone, then
 * freed, and release(arg) called for what the driver keeps besides, if
 * release is not NULL. 0, or ENOMEM when it could not be set going, the
 * host then left as it is.
 */
extern int scsi_remove_host_later(scsi_host*host,void(*release)(void*arg),void*arg);
extern int scsi_scan_host(scsi_host*host);
extern int scsi_scan_target(scsi_host*host,unsigned target,unsigned lun,scsi_device**out);
extern int scsi_rescan_host(scsi_host*host);
extern int scsi_rescan_target(scsi_host*host,unsigned target,unsigned lun);
extern int scsi_remove_target(scsi_host*host,unsigned target,unsigned lun);
/* Lookup and scan outputs are referenced and require scsi_device_put(). */
extern scsi_device*scsi_device_lookup(scsi_host*host,unsigned target,unsigned lun);
extern scsi_device*scsi_device_get(scsi_device*device);
extern void scsi_device_put(scsi_device*device);
/* The disk must remain pinned; returns NULL for non-SCSI disks. */
extern scsi_device*scsi_disk_device(gendisk*disk);

extern int scsi_execute(
	scsi_device*device,const void*cdb,unsigned cdb_len,
	scsi_data_direction direction,void*data,size_t data_len,uint8_t*sense
);
extern int scsi_execute_timeout(
	scsi_device*device,const void*cdb,unsigned cdb_len,
	scsi_data_direction direction,void*data,size_t data_len,uint8_t*sense,
	uint32_t timeout_ms
);
extern int scsi_execute_timeout_result(
	scsi_device*device,const void*cdb,unsigned cdb_len,
	scsi_data_direction direction,void*data,size_t data_len,uint8_t*sense,
	uint32_t timeout_ms,bool short_ok,scsi_result*result
);
extern int scsi_execute_crypt(
	scsi_device*device,const void*cdb,unsigned cdb_len,
	scsi_data_direction direction,void*data,size_t data_len,uint8_t*sense,
	const bio_crypt_ctx*crypt_ctx,blk_crypto_keyslot*crypt_keyslot
);
extern int scsi_test_unit_ready(scsi_device*device);
extern int scsi_inquiry(scsi_device*device,void*data,size_t length);
extern int scsi_inquiry_vpd(
	scsi_device*device,uint8_t page,void*data,size_t length,size_t*actual
);
extern int scsi_normalize_unit_serial(
	const uint8_t*data,size_t length,char*out,size_t out_size,
	size_t*bad_offset,uint8_t*bad_value
);
#define SCSI_HAS_UNIT_SERIAL_NORMALIZER 1
extern int scsi_read_capacity(scsi_device*device,uint64_t*blocks,
	uint32_t*sector_size,uint32_t*physical_block_size);
extern int scsi_mode_sense_write_protected(scsi_device*device,bool*protected);
extern int scsi_probe_discard(scsi_device*device);
extern int scsi_unmap(scsi_device*device,uint64_t lba,uint32_t blocks);
extern int scsi_read_blocks(scsi_device*device,uint64_t lba,uint32_t blocks,void*data);
extern int scsi_write_blocks(scsi_device*device,uint64_t lba,uint32_t blocks,const void*data);
extern int scsi_read_blocks_crypt(
	scsi_device*device,uint64_t lba,uint32_t blocks,void*data,
	const bio_crypt_ctx*crypt_ctx,blk_crypto_keyslot*crypt_keyslot
);
extern int scsi_write_blocks_crypt(
	scsi_device*device,uint64_t lba,uint32_t blocks,const void*data,
	const bio_crypt_ctx*crypt_ctx,blk_crypto_keyslot*crypt_keyslot
);
extern int scsi_synchronize_cache(scsi_device*device);

#ifdef __cplusplus
}
#endif
#endif
