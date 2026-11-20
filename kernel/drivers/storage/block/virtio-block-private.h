/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_STORAGE_BLOCK_VIRTIO_BLOCK_PRIVATE_H
#define _KERNEL_DRIVERS_STORAGE_BLOCK_VIRTIO_BLOCK_PRIVATE_H
#include<stdbool.h>
#include<kernel/storage/block.h>

extern int virtio_blk_hwkm_enable(request_queue*queue);
extern int virtio_blk_hwkm_disable(request_queue*queue);
extern int virtio_blk_hwkm_fail_evict(request_queue*queue,int error);
extern bool virtio_blk_hwkm_stats(request_queue*queue,unsigned*programs,
	unsigned*duplicates,unsigned*evicts);
extern int virtio_blk_hwkm_transform(request_queue*queue,const bio*b,
	void*bounce,size_t bytes,bool encrypt);
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/storage/block.h>
#include<kernel/task/sync.h>

#define VIRTIO_BLK_T_IN 0U
#define VIRTIO_BLK_T_OUT 1U
#define VIRTIO_BLK_T_FLUSH 4U
#define VIRTIO_BLK_T_GET_ID 8U

extern int virtio_blk_validate_used(uint32_t type,uint32_t used,size_t bytes);
extern int virtio_blk_sync_wait(bio*b,completion*driver_done);

#endif
