/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_STORAGE_VIRTIO_BLOCK_TEST_H
#define _KERNEL_STORAGE_VIRTIO_BLOCK_TEST_H
#include<stdbool.h>
#include<kernel/storage/block.h>

/* Test-only software HWKM profile on a virtio-blk disk. */
extern int virtio_blk_test_hwkm_enable(gendisk*disk);
extern int virtio_blk_test_hwkm_disable(gendisk*disk);
extern int virtio_blk_test_hwkm_fail_evict(gendisk*disk,int error);
extern bool virtio_blk_test_hwkm_stats(gendisk*disk,unsigned*programs,
	unsigned*duplicates,unsigned*evicts);

#endif
