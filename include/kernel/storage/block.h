/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-style block device interface
 *
 */

#ifndef _KERNEL_BLOCK_H
#define _KERNEL_BLOCK_H
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<sys/stat.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/rwsem.h>
#include<kernel/task/workqueue.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/page.h>
#include<kernel/storage/block-partition.h>
#ifdef __cplusplus
extern "C"{
#endif

#define BLOCK_SECTOR_SIZE 512U
#define BLOCK_LEGACY_PARTITIONS 15U
#define BLOCK_MAX_PARTITIONS 128U
#define BLOCK_EXTENDED_MAJOR 259U
#define BLKROGET 0x125EU
#define BLKROSET 0x125DU
#define BLKSSZGET 0x1268U
#define BLKALIGNOFF 0x127AU
#define BLKPBSZGET 0x127BU
#define BLKGETSIZE64 0x80081272U
#define BLKGETDISKSEQ 0x80081280U
#define BLKDISCARD 0x1277U
#define BLKSECDISCARD 0x127DU
#define BLK_READONLY_MAX_RANGES 10U

#define BLK_CRYPTO_MAX_RAW_KEY_SIZE 64U
#define BLK_CRYPTO_MAX_HW_WRAPPED_KEY_SIZE 128U
#define BLK_CRYPTO_MAX_ANY_KEY_SIZE BLK_CRYPTO_MAX_HW_WRAPPED_KEY_SIZE
#define BLK_CRYPTO_SW_SECRET_SIZE 32U
#define BLK_CRYPTO_MAX_IV_SIZE 32U
#define BLK_CRYPTO_DUN_ARRAY_SIZE (BLK_CRYPTO_MAX_IV_SIZE/sizeof(uint64_t))

#define BIO_CRYPT_SKIP_DEFAULT_KEY BIT(0)
#define BIO_CRYPT_DEFAULT_KEY_CONSUMED BIT(1)
#define BIO_CRYPT_RAW_VIEW BIT(2)

typedef uint64_t sector_t;
typedef struct gendisk gendisk;
typedef struct blk_readonly_range{
	sector_t start,sectors;
}blk_readonly_range;
typedef struct blk_readonly_policy{
	spinlock lock;
	uint64_t refused;
	gendisk*window_disk;
	sector_t window_start,window_sectors;
	blk_readonly_range window_ranges[BLK_READONLY_MAX_RANGES];
	unsigned window_range_count;
	bool enabled,stopped,window_open;
}blk_readonly_policy;
typedef struct bio_vec bio_vec;
typedef struct bio bio;
typedef struct request request;
typedef struct request_queue request_queue;
typedef struct blk_partition_scan blk_partition_scan;
typedef struct blk_plug blk_plug;
typedef struct blk_range_claim blk_range_claim;
struct blk_write_fence;
typedef struct block_device_operations block_device_operations;
typedef struct blk_crypto_config blk_crypto_config;
typedef struct blk_crypto_key blk_crypto_key;
typedef struct bio_crypt_ctx bio_crypt_ctx;
typedef struct blk_crypto_keyslot blk_crypto_keyslot;
typedef struct blk_crypto_profile blk_crypto_profile;
typedef struct blk_crypto_ll_ops blk_crypto_ll_ops;
typedef struct sysfs_attribute sysfs_attribute;
typedef struct queue_limits queue_limits;
typedef void(*bio_end_io_t)(bio*bio);

typedef struct blk_cpu_stats{
	uint64_t reads, read_sectors, read_ticks;
	uint64_t read_merges;
	uint64_t writes, write_sectors, write_ticks;
	uint64_t write_merges;
	uint64_t flushes, flush_ticks;
	uint64_t discards, discard_sectors, discard_ticks;
}blk_cpu_stats;

typedef struct blk_stat_summary{
	uint64_t reads, read_merges, read_sectors, read_ticks;
	uint64_t writes, write_merges, write_sectors, write_ticks;
	uint64_t in_flight, io_ticks, time_in_queue, total_ticks;
	uint64_t reads_in_flight, writes_in_flight;
	uint64_t discards, discard_merges, discard_sectors, discard_ticks;
	uint64_t flushes, flush_ticks;
}blk_stat_summary;

typedef enum bio_op{
	BIO_READ,
	BIO_WRITE,
	BIO_FLUSH,
	BIO_RESET,
	BIO_DISCARD,
	BIO_SECURE_ERASE,
}bio_op;

#define REQ_SYNC BIT(0)
#define REQ_META BIT(1)
#define REQ_PREFLUSH BIT(2)
#define REQ_FUA BIT(3)
#define REQ_RAHEAD BIT(4)
#define REQ_NOMERGE BIT(5)
#define REQ_VALID_MASK (REQ_SYNC|REQ_META|REQ_PREFLUSH|REQ_FUA|REQ_RAHEAD|REQ_NOMERGE)

typedef enum blk_crypto_mode_num{
	BLK_ENCRYPTION_MODE_INVALID,
	BLK_ENCRYPTION_MODE_AES_256_XTS,
	BLK_ENCRYPTION_MODE_MAX,
}blk_crypto_mode_num;

typedef enum blk_crypto_key_type{
	BLK_CRYPTO_KEY_TYPE_RAW=BIT(0),
	BLK_CRYPTO_KEY_TYPE_HW_WRAPPED=BIT(1),
}blk_crypto_key_type;

struct blk_crypto_config{
	blk_crypto_mode_num crypto_mode;
	unsigned data_unit_size;
	unsigned dun_bytes;
	blk_crypto_key_type key_type;
};

struct blk_crypto_key{
	blk_crypto_config crypto_cfg;
	unsigned data_unit_size_bits;
	unsigned size;
	uint8_t bytes[BLK_CRYPTO_MAX_ANY_KEY_SIZE];
};

struct bio_crypt_ctx{
	const blk_crypto_key*bc_key;
	uint64_t bc_dun[BLK_CRYPTO_DUN_ARRAY_SIZE];
	const void*fscrypt_inode;
	bool software; /* transient raw key, never retain in a hardware keyslot */
};

struct blk_crypto_ll_ops{
	int(*keyslot_program)(
		blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot
	);
	int(*keyslot_evict)(
		blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot
	);
	int(*derive_sw_secret)(
		blk_crypto_profile*profile,const uint8_t*eph_key,size_t eph_key_size,
		uint8_t sw_secret[BLK_CRYPTO_SW_SECRET_SIZE]
	);
};

struct blk_crypto_profile{
	/* Driver-owned capability and hardware operation fields. */
	blk_crypto_ll_ops ll_ops;
	unsigned max_dun_bytes_supported;
	unsigned key_types_supported;
	unsigned modes_supported[BLK_ENCRYPTION_MODE_MAX];
	void*private;
	/* Core-owned fields. */
	mutex lock;
	completion idle_slots;
	blk_crypto_keyslot*slots;
	unsigned num_slots;
	unsigned active_users;
	uint64_t use_sequence;
	int poison_error;
	bool initialized;
	bool destroying;
	bool poisoned;
};

struct bio_vec{
	void*data;
	size_t len;
	page*page;
	size_t offset;
};

header_func void*bio_vec_data(const bio_vec*vec){
	if(!vec)return NULL;
	return vec->page?(uint8_t*)page_to_virt(vec->page)+vec->offset:vec->data;
}

struct bio{
	gendisk*disk;
	sector_t sector;
	bio_op op;
	unsigned opf;
	bio_vec*vecs;
	size_t vec_count;
	size_t bytes;
	int status;
	completion done;
	completion*waiter;
	int*wait_status;
	/* Keep this BIO and its vectors alive through end_io and until @done is
	 * published. An asynchronous owner using a private end_io signal must
	 * retain them until the core completes @done; waited callers keep them
	 * until the wait returns. */
	bio_end_io_t end_io;
	void*private;
	void*holder;
	/* The originating raw write may pass mounted claims in stacked layers. */
	bool raw_write_unprotected;
	bio*bi_next;
	request*request;
	bio_crypt_ctx*crypt_ctx;
	uint32_t crypt_flags;
	void*crypt_default_key_owner;
	bool buffer_write;
	/* Set by the block core only while the request is dispatched. */
	blk_crypto_keyslot*crypt_keyslot;
	/* Meaningful only for BIO_RESET. */
	bool extended_verify;
	bool stat_active;
	uint64_t stat_start_tick;
};

struct request{
	bio*bios,*bio_tail;
	bio dispatch;
	bio_vec*vecs;
	request_queue*queue;
	request*next;
	sector_t sector;
	size_t bytes,vec_count;
	size_t vec_capacity;
	uint64_t start_time,queued_at;
	bio_op op;
	unsigned opf;
	unsigned merged;
	int status;
	unsigned state;
	bool barrier;
	bool post_flush;
	bool dispatching;
	bool extended_verify;
	bio_crypt_ctx*crypt_ctx;
	blk_crypto_keyslot*crypt_keyslot;
};

typedef enum blk_scheduler{
	BLK_SCHED_NONE,
	BLK_SCHED_MQ_DEADLINE,
}blk_scheduler;

struct blk_plug{
	request*head,*tail;
	task*owner;
	blk_plug*parent;
	unsigned count;
};

struct queue_limits{
	uint64_t max_sectors;
	unsigned max_segments;
	size_t max_segment_size;
	unsigned logical_block_size,physical_block_size;
	unsigned dma_alignment,virt_boundary;
	bool fua_supported;
};

struct request_queue{
	spinlock lock;
	request*head;
	request*tail;
	request*completed_head;
	request*completed_tail;
	unsigned in_flight,queue_depth;
	blk_scheduler scheduler;
	bio_op batch_op;
	unsigned batch_remaining;
	bool barrier_active;
	bool dispatch_active;
	queue_limits limits;
	work_struct work;
	work_struct progress_work,complete_work;
	blk_crypto_profile*crypto_profile;
	bool crypto_passthrough;
};

struct block_device_operations{
	int(*submit)(gendisk*disk,bio*bio);
	int(*flush)(gendisk*disk);
	/* Stacked devices report whether every lower layer guarantees flush. */
	bool(*flush_supported)(gendisk*disk);
	bool(*open_allowed)(gendisk*disk);
	/* Reserve an opener atomically with driver lifecycle state. */
	int(*open_reserve)(gendisk*disk);
	/* Release an open_reserve() reservation atomically with driver lifecycle state. */
	void(*close_release)(gendisk*disk);
	/* Optional lifecycle check before a partition rescan. */
	int(*rescan_allowed)(gendisk*disk);
	/* Linux-compatible device-specific ioctls, when the generic block view
	 * cannot represent an operation. */
	int(*ioctl)(gendisk*disk,file*file,uint64_t action,uint64_t value,
		struct mm_struct*mm,intn_t*result);
	/* Executed in request-queue order, never synthesized from flush. */
	int(*reset)(gendisk*disk,bool extended_verify);
	/* Last /dev reference dropped; runs in task context, may sleep. */
	void(*release)(gendisk*disk);
	/* Restricted UFS boot-LUN attribute access; NULL means unsupported. */
	int(*boot_lun_read)(gendisk*disk,uint8_t*value);
	int(*boot_lun_write)(gendisk*disk,uint8_t value);
	/* A stacked device: a layer below it is gone, so it cannot do I/O either. */
	bool(*lower_gone)(gendisk*disk);
	/* A stacked device: the index-th disk directly below, pinned. ENOENT past
	 * the last, ENODEV where that layer is on no disk or it is going. May sleep. */
	int(*lower)(gendisk*disk,unsigned index,gendisk**lower);
};

/* Driver-supplied stable identity; the block core neither reads the device nor
 * changes these strings after publication. */
typedef struct blk_disk_identity{
	char bus[16];
	char vendor[32];
	char model[64];
	char serial[80];
	char revision[24];
	char designator[128];
	char scsi_id[FILE_NAME_MAX];
	/* Android controller path and Linux ID_PATH, respectively. */
	char controller[FILE_NAME_MAX];
	char path[FILE_NAME_MAX];
	char usb_serial[80];
	char usb_vendor[32];
	char usb_product[64];
	uint32_t namespace_id;
	uint32_t scsi_target;
	uint32_t scsi_lun;
	uint8_t namespace_uuid[16];
	uint8_t namespace_nguid[16];
	uint8_t eui64[8];
	uint8_t usb_revision;
	bool namespace_valid;
	bool scsi_valid;
}blk_disk_identity;

struct gendisk{
	struct bdev_mapping*buffers;
	bool mapping_registered;
	char name[FILE_NAME_MAX];
	char part_label[FILE_NAME_MAX];
	blk_disk_identity*identity;
	/* The controller whose DMA serves a whole disk, or NULL. */
	struct device*controller;
	dev_t dev;
	sector_t capacity;
	sector_t start_sector;
	/* Original on-disk partition length, preserved across media rescans. */
	sector_t partition_capacity;
	unsigned logical_block_size;
	/* Largest aligned raw file I/O request accepted by the driver. */
	size_t max_raw_io_bytes;
	/* Zero physical geometry means the driver has not reported it. */
	unsigned physical_block_size;
	unsigned io_align;
	unsigned minimum_io_size;
	unsigned optimal_io_size;
	unsigned alignment_offset;
	sector_t max_discard_sectors;
	unsigned discard_granularity;
	sector_t max_secure_erase_sectors;
	unsigned secure_erase_granularity;
	bool discard_zeroes;
	bool read_only;
	/* Read-only for ordinary I/O, but discard/erase remains permitted. */
	bool erase_read_only;
	blk_readonly_policy*readonly_policy;
	bool hardware_read_only;
	bool removable;
	bool no_media;
	/* The device can never do I/O again; see blk_disk_gone(). */
	bool gone;
	bool write_caching;
	/* This disk is a kernel-owned volatile copy, never its source media. */
	bool private_copy;
	bool protection_valid;
	bool write_protected;
	bool boot_lun_valid;
	bool boot_lun_enabled;
	uint8_t boot_lun;
	uint32_t ufs_device_descriptor_crc;
	uint32_t ufs_unit_descriptor_crc;
	bool lun_valid;
	uint8_t lun;
	/* A whole disk whose content is never a partition table, such as dm-N. */
	bool no_partition_scan;
	blk_partition_info partition;
	request_queue*queue;
	const block_device_operations*ops;
	void*private;
	gendisk*parent;
	gendisk*partitions[BLOCK_MAX_PARTITIONS];
	blk_partition_scan*partition_scan;
	mutex partition_lock;
	task*partition_owner;
	struct cpu*partition_owner_cpu;
	bool partition_owner_active;
	/* Claims are kept on the whole-disk ancestor and cover its partitions. */
	spinlock claim_lock;
	void*claim_holder;
	unsigned claim_count;
	unsigned shared_claim_count;
	bool rescan_active;
	/* Mount claims cover only the requesting disk's native logical range. */
	blk_range_claim*range_claims;
	file*partition_editor;
	/* A view's fence and the ancestor's count are protected by claim_lock. */
	const struct blk_write_fence*write_fence;
	unsigned write_fence_count;
	mutex raw_io_lock;
	void* transaction_owner;
	void* transaction_disk;
	void* transaction_raw_token;
	void* raw_claim_token;
	unsigned transaction_raw_writers;
	uint64_t transaction_generation;
	wait_queue transaction_wait;
	sector_t transaction_start;
	sector_t transaction_count;
	/* Protected by claim_lock, separate from persistent filesystem claims. */
	void*raw_owner;
	bool raw_write_claim;
	/* This raw write deliberately bypasses a mounted filesystem's claim. */
	bool raw_write_unprotected;
	/* Protects publication and open/request users during hot removal. */
	spinlock lifetime_lock;
	unsigned openers;
	unsigned file_openers;
	unsigned probe_users;
	completion probe_idle;
	bool probe_stopped;
	unsigned in_flight;
	bool registered;
	bool registry_registered;
	bool removing;
	/* Driver requested removal while open handles still exist. */
	bool removal_pending;
	/* Serializes a partition-close retry of the parent release callback. */
	bool retry_active;
	/* While the disk goes away, ops->release also follows the last blk_disk_put() or probe. */
	bool release_last;
	bool remove_active;
	work_struct deferred_release;
	uint64_t registry_id;
	spinlock stat_lock;
	blk_cpu_stats*cpu_stats;
	sysfs_attribute*stats_attr;
	sysfs_attribute*inflight_attr;
	sysfs_attribute*scheduler_attr;
	char stats_path[FILE_PATH_MAX];
	char inflight_path[FILE_PATH_MAX];
	char scheduler_path[FILE_PATH_MAX];
	uint64_t stat_queued_updated;
	uint64_t stat_io_ticks, stat_time_in_queue;
	unsigned stat_io_depth;
	unsigned stat_read_depth,stat_write_depth;
	/* Shared by a whole disk and its partitions, as Linux's diskseq is. */
	uint64_t diskseq;
	/* The whole disk serializes generation changes with cached read delivery. */
	struct rw_semaphore media_lock;
	uint64_t media_generation;
	uint64_t partition_generation;
	uint64_t read_bytes,write_bytes,read_ops,write_ops,errors;
	list registry_node;
};

extern void blk_queue_init(request_queue*queue);
/*
 * A driver's deferred completion of submitted I/O, safe to queue from its
 * interrupt handler. The work must not sleep on I/O. A driver calls
 * blk_io_completion_prepare() at probe, which may sleep.
 */
extern void blk_queue_io_completion(work_struct*work);
extern void blk_io_completion_prepare(void);
extern void blk_start_plug(blk_plug*plug);
extern void blk_finish_plug(blk_plug*plug);
extern void blk_task_flush_plug(task*task);
extern void blk_readonly_init(blk_readonly_policy*policy);
extern int blk_readonly_check(blk_readonly_policy*policy,bio_op op);
extern int blk_readonly_refuse(blk_readonly_policy*policy);
extern int blk_readonly_reject(blk_readonly_policy*policy);
extern bool blk_readonly_stopped(blk_readonly_policy*policy);
extern int blk_readonly_window_begin(blk_readonly_policy*policy,gendisk*disk,
	sector_t start,sector_t sectors);
extern int blk_readonly_window_begin_ranges(blk_readonly_policy*policy,gendisk*disk,
	const blk_readonly_range*ranges,unsigned count);
extern void blk_readonly_window_end(blk_readonly_policy*policy);
extern bool blk_readonly_window_open(blk_readonly_policy*policy);
extern bool blk_readonly_window_disk_open(blk_readonly_policy*policy,gendisk*disk);
extern bool blk_readonly_window_contains(blk_readonly_policy*policy,gendisk*disk,
	sector_t start,sector_t sectors);
/* Allocation belongs to the block core; partitions share their parent's. */
extern blk_disk_identity*blk_disk_identity_get(gendisk*disk);
extern void blk_disk_identity_put(gendisk*disk);
extern void bio_endio(bio*bio,int status);
extern int submit_bio(bio*bio);
extern int submit_bio_wait(bio*bio);
#ifdef CONFIG_FULL_SELFTEST
extern bool blk_test_sched_enabled(void);
extern void blk_test_set_sched_off(bool off);
extern void blk_test_set_bio_endio_hook(void(*hook)(bio*,void*),void*context);
extern void blk_test_set_nested_wait_hook(void(*hook)(void));
#endif
extern int blk_crypto_init_key(
	blk_crypto_key*key,const uint8_t*key_bytes,size_t key_size,
	blk_crypto_key_type key_type,blk_crypto_mode_num crypto_mode,
	unsigned dun_bytes,unsigned data_unit_size
);
extern int bio_crypt_set_ctx(
	bio*bio,const blk_crypto_key*key,const uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]
);
extern int fscrypt_bio_set_ctx(
	bio*bio,const void*inode,const blk_crypto_key*key,
	const uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]
);
extern const void*bio_crypt_fscrypt_inode(const bio*bio);
extern void bio_crypt_free_ctx(bio*bio);
extern int bio_crypt_clone_ctx(bio*dst,const bio*src);
extern void blk_crypto_dun_increment(
	uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE],uint64_t increment);
extern int bio_crypt_ctx_advance(bio_crypt_ctx*ctx,size_t bytes);
extern bool bio_crypt_dun_is_contiguous(
	const bio_crypt_ctx*ctx,size_t bytes,
	const uint64_t next_dun[BLK_CRYPTO_DUN_ARRAY_SIZE]
);
extern bool blk_crypto_config_supported(
	const blk_crypto_profile*profile,const blk_crypto_config*config
);
extern void blk_crypto_intersect_capabilities(
	blk_crypto_profile*parent,const blk_crypto_profile*child
);
extern bool blk_crypto_has_capabilities(
	const blk_crypto_profile*target,const blk_crypto_profile*reference
);
extern void blk_crypto_update_capabilities(
	blk_crypto_profile*dst,const blk_crypto_profile*src
);
extern int blk_crypto_profile_init(
	blk_crypto_profile*profile,unsigned num_slots
);
/* EBUSY and hardware errors leave the profile intact for a later retry. */
extern int blk_crypto_profile_destroy(blk_crypto_profile*profile);
extern int blk_crypto_get_keyslot(
	blk_crypto_profile*profile,const blk_crypto_key*key,blk_crypto_keyslot**slot
);
extern int blk_crypto_get_fresh_keyslot(
	blk_crypto_profile*profile,const blk_crypto_key*key,blk_crypto_keyslot**slot
);
extern void blk_crypto_put_keyslot(blk_crypto_keyslot*slot);
extern int blk_crypto_keyslot_take_ownership(blk_crypto_keyslot*slot,blk_crypto_key*key);
extern unsigned blk_crypto_keyslot_index(const blk_crypto_keyslot*slot);
extern bool blk_crypto_keyslot_matches(const blk_crypto_keyslot*slot,const blk_crypto_profile*profile,const blk_crypto_key*key);
extern int blk_crypto_evict_key(
	blk_crypto_profile*profile,const blk_crypto_key*key
);
/*
 * Wait for outstanding users, then evict once and return the actual result.
 * A provider failure poisons the profile with that errno: every later
 * provider entry returns the same error without calling the provider again,
 * and the isolated key copy is retained until reboot.
 */
extern int blk_crypto_evict_key_sync(
	blk_crypto_profile*profile,const blk_crypto_key*key
);
#ifdef CONFIG_FULL_SELFTEST
extern void blk_crypto_test_set_evict_wait_hook(void(*hook)(void));
#endif
extern int blk_crypto_reprogram_all_keys(blk_crypto_profile*profile);
extern int blk_crypto_derive_sw_secret(
	blk_crypto_profile*profile,const uint8_t*eph_key,size_t eph_key_size,
	uint8_t sw_secret[BLK_CRYPTO_SW_SECRET_SIZE]
);
#ifdef CONFIG_FULL_SELFTEST
extern const blk_crypto_key*blk_crypto_test_slot_key(const blk_crypto_profile*profile,unsigned slot);
extern bool blk_crypto_test_slot_key_owned(const blk_crypto_profile*profile,unsigned slot);
extern const blk_crypto_key*blk_crypto_test_owned_key(const blk_crypto_profile*profile,unsigned slot);
extern unsigned blk_crypto_test_zeroized_keys(void);
extern void blk_crypto_test_reset_zeroized(void);
extern void blk_crypto_test_note_zeroized(void);
extern void blk_disk_test_fail_add_disk(int error);
extern int blk_disk_test_add_unprobed(gendisk*disk);
#endif
extern int blk_read(gendisk*disk,sector_t sector,void*data,size_t bytes);
extern int blk_read_flags(gendisk*disk,sector_t sector,void*data,size_t bytes,unsigned opf);
extern int blk_write(gendisk*disk,sector_t sector,const void*data,size_t bytes);
extern int blk_write_flags(gendisk*disk,sector_t sector,const void*data,size_t bytes,unsigned opf);
extern int blk_write_owner(gendisk*disk,sector_t sector,const void*data,size_t bytes,void*holder);
extern int blk_discard(gendisk*disk,sector_t sector,size_t bytes,bool secure);
extern int blk_write_owner_unprotected(
	gendisk*disk,sector_t sector,const void*data,size_t bytes,void*holder,
	bool unprotected
);
extern int blk_read_raw(gendisk*disk,sector_t sector,void*data,size_t bytes);
extern int blk_write_raw(gendisk*disk,sector_t sector,const void*data,size_t bytes,void*holder);
extern int blk_write_owner_flags(
	gendisk*disk,sector_t sector,const void*data,size_t bytes,
	unsigned opf,void*holder
);
extern int blk_flush(gendisk*disk);
extern bool blk_flush_supported(gendisk*disk);
extern int blk_reset(gendisk*disk,bool extended_verify);
extern int blk_claim(gendisk*disk,void*holder);
extern void blk_release(gendisk*disk,void*holder);
extern int blk_claim_shared(gendisk*disk);
extern void blk_release_shared(gendisk*disk);
extern int blk_claim_range(gendisk*disk,void*holder,sector_t start,sector_t count);
extern int blk_convert_range(gendisk*disk,void*holder,sector_t start,sector_t count,bool shared);
extern int blk_claim_range_shared(gendisk*disk,void*holder,sector_t start,sector_t count);
extern void blk_release_range(gendisk*disk,void*holder,sector_t start,sector_t count);
/* Return ENOENT when the exact holder/range claim is not present. */
extern int blk_release_range_checked(
	gendisk*disk,void*holder,sector_t start,sector_t count);
/* Drop all claims owned by an open file description before its last fd dies. */
extern void blk_release_holder(gendisk*disk,void*holder);
extern int blk_transaction_begin(gendisk*disk,void*owner,sector_t start,sector_t count);
extern int blk_transaction_end(gendisk*disk,void*owner);
extern int blk_transaction_end_wait(gendisk*disk,void*owner);
extern int blk_raw_write_begin_owner(
	gendisk*disk,void*token,void*owner,bool*took_lock
);
extern void blk_raw_write_end_owner(
	gendisk*disk,void*token,void*owner,bool took_lock
);
extern bool blk_claimed(gendisk*disk);
extern bool blk_range_claimed(gendisk*disk,sector_t start,sector_t count);
extern int blk_rescan_partitions(gendisk*disk);
#ifdef CONFIG_FULL_SELFTEST
typedef void(*blk_rescan_test_hook)(gendisk*disk,void*private);
extern void blk_rescan_test_set_hook(blk_rescan_test_hook hook,void*private);
typedef void(*blk_disk_test_hook)(gendisk*disk,void*private);
extern void blk_disk_test_set_post_reserve_hook(blk_disk_test_hook hook,void*private);
extern void blk_disk_test_set_close_hook(blk_disk_test_hook hook,void*private);
#endif
extern gendisk*blk_disk_get_by_name(const char*name);
extern gendisk*blk_disk_get_by_partlabel(const char*label);
extern void blk_disk_put(gendisk*disk);
extern int add_disk(gendisk*disk);
/* A device number under BLOCK_EXTENDED_MAJOR, for disks without a major of their own */
extern dev_t blk_alloc_extended_dev(void);
extern unsigned blk_alignment_granularity(const gendisk*disk);
extern unsigned blk_disk_alignment_offset(const gendisk*disk,sector_t start_sector);
extern gendisk*blk_file_disk(file*fo);
extern int blk_partition_edit(file*fo,bool acquire);
extern int blk_partition_edit_claim(gendisk*disk,file*owner,bool acquire);
extern int blk_rescan_partitions_owner(gendisk*disk,file*owner);
/* Unpublish a disk and its partitions. EBUSY is retryable after users drain. */
extern int del_disk(gendisk*disk);
extern int del_disk_no_notify(gendisk*disk);
/* kernel/fs/core/url.c: drop the filesystems URL access keeps mounted on disk. */
extern void file_url_forget_disk(gendisk*disk);
extern int blk_disk_enter_io(gendisk*disk);
extern int blk_disk_enter_tree(gendisk*disk);
extern void blk_disk_exit_tree(gendisk*disk);
extern void blk_disk_exit_io(gendisk*disk);
extern void blk_disk_pin_io(gendisk*disk);
extern void blk_disk_unpin_io(gendisk*disk);
extern void blk_disk_retry_release_locked(gendisk*disk);
extern int blk_parse_partitions(gendisk*disk);
extern int ramdisk_create(const char*name,dev_t dev,size_t bytes,gendisk**out);
extern void blk_disk_stats_get(gendisk*disk,blk_stat_summary*stats);
extern int blk_disk_stats_publish(gendisk*disk);
extern void blk_disk_stats_unpublish(gendisk*disk);
#ifdef CONFIG_FULL_SELFTEST
extern uint64_t blk_stat_test_ticks_to_milliseconds(
	uint64_t ticks,uint64_t frequency);
extern void blk_test_set_queue_wake_hook(
	void(*hook)(request_queue*,bool,void*),void*context
);
extern void blk_test_set_finish_bio_hook(
	void(*hook)(bio*,void*),void*context
);
extern void blk_test_set_put_hook(void(*hook)(gendisk*));
#endif

#ifdef __cplusplus
}
#endif
#endif
