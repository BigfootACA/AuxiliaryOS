/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef KERNEL_FS_VIRTIO_FS_PRIVATE_H
#define KERNEL_FS_VIRTIO_FS_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/sync.h>
#include<kernel/virtio/virtio.h>
#include<linux/fuse.h>

#define VIRTIO_ID_FS 26U
#define VIRTIO_FS_MAX_TAG 36U
#define VIRTIO_FS_MAX_REQUEST (64U*1024U)
#define VIRTIO_FS_MAX_READ (VIRTIO_FS_MAX_REQUEST-sizeof(fuse_out_header))
#define VIRTIO_FS_QUEUE_COUNT 2U

typedef struct virtio_fs_transport virtio_fs_transport;
typedef struct virtio_fs_super virtio_fs_super;
typedef struct virtio_fs_file virtio_fs_file;

struct virtio_fs_transport{
	virtio_device*vdev;
	virtio_queue*hiprio_queue;
	virtio_queue*request_queue;
	mutex rpc_lock;
	spinlock active_lock;
	void*active;
	bool online;
	bool removed;
	unsigned refs;
	uint32_t queue_count;
	uint32_t max_request;
	char tag[VIRTIO_FS_MAX_TAG+1U];
	virtio_fs_transport*next;
};

struct virtio_fs_super{
	virtio_fs_transport*transport;
	mutex lock;
	uint64_t next_unique;
	uint32_t max_write;
	uint64_t max_readahead;
};

struct virtio_fs_file{
	virtio_fs_super*super;
	uint64_t nodeid;
	uint64_t fh;
	uint64_t size;
	uint32_t mode;
	uint64_t dir_offset;
	size_t dir_index;
	size_t dir_used;
	size_t dir_pos;
	uint8_t*dir_buffer;
	size_t dir_capacity;
	bool root;
	bool directory;
};

extern virtio_fs_transport*virtio_fs_transport_find(const char*tag);
extern void virtio_fs_transport_put(virtio_fs_transport*transport);
extern uint64_t virtio_fs_next_unique(virtio_fs_super*super);
extern int virtio_fs_rpc(
	virtio_fs_super*super,const void*request,size_t request_length,
	void*response,size_t response_capacity,size_t*response_length
);
extern int virtio_fs_rpc_no_reply(
	virtio_fs_super*super,const void*request,size_t request_length
);

#endif
