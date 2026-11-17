/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_FS_FUSE_PRIVATE_H
#define KERNEL_FS_FUSE_PRIVATE_H
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/sync.h>
#include<linux/fuse.h>
#include"../core/node-index.h"

#define FUSE_MAX_REQUEST (64U*1024U)
#define FUSE_MAX_READ (FUSE_MAX_REQUEST-sizeof(fuse_out_header))
#define FUSE_SUPER_MAGIC 0x65735546U

static inline bool fuse_queue_has_space(
	uint32_t pending,uint32_t max_background,
	uint32_t congestion_threshold,bool aborted
){
	return aborted||pending<(congestion_threshold?:max_background);
}

typedef struct fuse_transport fuse_transport;
typedef struct fuse_super fuse_super;
typedef struct fuse_inode fuse_inode;
typedef struct fuse_connection_info{
	uint64_t id;
	uint32_t owner_uid;
	uint32_t pending;
	uint32_t max_background;
	uint32_t congestion_threshold;
	bool connected;
	bool aborted;
	bool mounted;
}fuse_connection_info;
struct fuse_transport{
	int(*rpc)(fuse_super*super,const void*in,size_t insize,void*out,size_t capacity,size_t*used);
	int(*forget)(fuse_super*super,const void*in,size_t size);
	int(*background)(fuse_super*super,const void*in,size_t size);
	void(*put)(fuse_transport*transport);
	void(*disconnect)(fuse_transport*transport);
	void*private;
};
struct fuse_super{
	filesystem*fs;
	fuse_transport*transport;
	mutex lock;
	spinlock attr_lock;
	fs_node_index nodes;
	uint64_t attr_version,invalidate_version;
	completion init_done;
	task*init_task;
	uint64_t next_unique;
	uint32_t max_write;
	uint32_t max_read;
	uint64_t max_readahead;
	uint32_t minor;
	uint32_t features;
	uint32_t max_pages;
	uint32_t uid;
	uint32_t gid;
	uint32_t rootmode;
	bool local;
	bool allow_other;
	bool default_permissions;
	bool initialized;
	bool no_access;
	int init_error;
};

extern uint64_t fuse_next_unique(fuse_super*super);
extern int fuse_ensure_init(fuse_super*super);
extern int fuse_start_init(fuse_super*super);
extern int fuse_accessible(fuse_super*super);
extern bool fuse_force(uint32_t opcode);
extern int fuse_call(fuse_super*super,uint32_t opcode,uint64_t nodeid,
	const void*payload,size_t size,const void*tail,size_t tail_size,
	void*out,size_t capacity,size_t*used);
extern int fuse_no_reply(fuse_super*super,uint32_t opcode,uint64_t nodeid,
	const void*payload,size_t size);
extern int fuse_background(fuse_super*super,uint32_t opcode,uint64_t nodeid,
	const void*payload,size_t size);
extern int fuse_dev_mount(filesystem*fs,fuse_super*super);
extern int fuse_dev_init(void);
extern int fuse_dev_connect(file*fo,fuse_transport**out);
extern void fuse_dev_set_mountpoint(fuse_transport*transport,
	const char*path);
extern size_t fuse_connection_mountpoint(uint64_t id,char*buf,size_t cap);
extern size_t fuse_connection_inventory(fuse_connection_info*info,
	size_t capacity);
extern int fuse_connection_info_get(uint64_t id,fuse_connection_info*info);
extern int fuse_connection_abort_by_id(uint64_t id);
extern int fuse_connection_limits_get(uint64_t id,uint32_t*max_background,
	uint32_t*threshold);
extern int fuse_connection_limits_set(uint64_t id,uint32_t max_background,
	uint32_t threshold);
extern void fuse_ipcbus_connection_add(void**slot,uint64_t id,
	uint32_t owner_uid);
extern void fuse_ipcbus_connection_remove(void**slot);
extern void fuse_ipcbus_connection_notify(void**slot);
extern fuse_transport*virtio_fs_connect(const char*tag);
#endif
