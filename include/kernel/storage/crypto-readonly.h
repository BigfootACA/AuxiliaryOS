/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_STORAGE_CRYPTO_READONLY_H
#define KERNEL_STORAGE_CRYPTO_READONLY_H
#include<kernel/storage/block.h>

/* Beyond the metadata key, a view can carry per-file FBE content keys: one for
 * system DE, user DE and user CE. The view forwards a read tagged with an FBE
 * crypt_ctx through that key; an untagged read uses the metadata key. */
#define BLK_CRYPTO_READONLY_MAX_FBE_KEYS 3U

typedef struct blk_crypto_readonly{
	gendisk disk;
	gendisk published;	/* the registered twin of disk, while the view is published */
	request_queue queue;
	blk_crypto_profile passthrough_profile;
	gendisk*source;
	blk_crypto_key key;
	blk_crypto_keyslot*slot;
	blk_crypto_key fbe_keys[BLK_CRYPTO_READONLY_MAX_FBE_KEYS];
	blk_crypto_keyslot*fbe_slots[BLK_CRYPTO_READONLY_MAX_FBE_KEYS];
	bool fbe_attempted[BLK_CRYPTO_READONLY_MAX_FBE_KEYS];
	unsigned fbe_count;
	int teardown_error;
	bool attempted,started;
	mutex io_lock;		/* held over every read, so that revoked waits for those under way */
	bool revoked;		/* the keys are gone: every read fails with ENODEV */
	unsigned holders;	/* the owner, and each of the two disks that was in use when revoked */
	work_struct free_work;
}blk_crypto_readonly;

/* The caller pins source through blk_crypto_readonly_destroy(), and this object until it is freed. */
extern int blk_crypto_readonly_init(blk_crypto_readonly*view,gendisk*source,const uint8_t*key,size_t size);
extern int blk_crypto_readonly_start(blk_crypto_readonly*view);
/* Register and program one per-file FBE content key (100-byte wrapped). The
 * returned key pointer is the one f2fs must set in its content crypt_ctx. */
extern int blk_crypto_readonly_init_fbe_key(blk_crypto_readonly*view,const uint8_t*key,size_t size,
	unsigned*index_out,const blk_crypto_key**key_out);
extern int blk_crypto_readonly_start_fbe_key(blk_crypto_readonly*view,unsigned index);
/* Register a read-only block device over the started view; destroy removes it. */
extern int blk_crypto_readonly_publish(blk_crypto_readonly*view,const char*name);
/* Ends the view at once, whoever still has it or the published disk open: waits for the reads under way, fails
 * every later one, and takes the keys out of their slots and out of memory. Returns the first failed eviction;
 * the profile may then still refer to the view, which must stay. */
extern int blk_crypto_readonly_destroy(blk_crypto_readonly*view);
/* Frees a destroyed view from the heap, once the last one who had it open is gone. */
extern void blk_crypto_readonly_free(blk_crypto_readonly*view);
#endif
