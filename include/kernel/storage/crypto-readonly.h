/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_STORAGE_CRYPTO_READONLY_H
#define KERNEL_STORAGE_CRYPTO_READONLY_H
#include<kernel/storage/block.h>

typedef struct blk_crypto_readonly{
	gendisk disk;
	request_queue queue;
	gendisk*source;
	blk_crypto_key key;
	blk_crypto_keyslot*slot;
	int teardown_error;
	bool attempted,started;
}blk_crypto_readonly;

/* The caller pins source and this object through successful destruction. */
extern int blk_crypto_readonly_init(blk_crypto_readonly*view,gendisk*source,const uint8_t*key,size_t size);
extern int blk_crypto_readonly_start(blk_crypto_readonly*view);
extern int blk_crypto_readonly_destroy(blk_crypto_readonly*view);
#endif
