/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_STORAGE_VIRTIO_BLOCK_TEST_H
#define _KERNEL_STORAGE_VIRTIO_BLOCK_TEST_H
#include<stdbool.h>
#include<kernel/storage/block.h>
#include<kernel/virtio/virtio.h>

/* Test-only software HWKM profile on a virtio-blk disk. */
extern int virtio_blk_test_hwkm_enable(gendisk*disk);
extern int virtio_blk_test_hwkm_disable(gendisk*disk);
extern int virtio_blk_test_hwkm_fail_evict(gendisk*disk,int error);
extern bool virtio_blk_test_hwkm_stats(gendisk*disk,unsigned*programs,
	unsigned*duplicates,unsigned*evicts);
#ifdef CONFIG_FULL_SELFTEST
extern sector_t virtio_blk_test_discard_segment_limit(sector_t maximum);
typedef int(*virtio_blk_test_discard_submit_fn)(
	void*context,sector_t sector,size_t bytes
);
extern int virtio_blk_test_discard_segments(
	sector_t start,size_t bytes,sector_t maximum,unsigned granularity,
	virtio_blk_test_discard_submit_fn submit,void*context
);
#endif
typedef void(*virtio_blk_test_inject_fn)(void*context);
extern int virtio_blk_test_complete_then_break(virtio_queue*vq,bio*first,
	bio*second,virtio_blk_test_inject_fn inject,void*context,unsigned timeout_ms);

#endif
