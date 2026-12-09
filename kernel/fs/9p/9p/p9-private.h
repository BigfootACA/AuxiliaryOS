/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_9P_PRIVATE_H
#define KERNEL_FS_9P_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/sync.h>
#include<kernel/virtio/virtio.h>

#define P9_MAX_MSIZE 65536U
#define P9_MAX_TAG 255U
#define P9_MAX_NAME 255U
#define P9_NOTAG UINT16_MAX
#define P9_NOFID UINT32_MAX

enum p9_message{
	P9_TLERROR=6,P9_RLERROR,
	P9_TSTATFS=8,P9_RSTATFS,
	P9_TLOPEN=12,P9_RLOPEN,
	P9_TLCREATE=14,P9_RLCREATE,
	P9_TSYMLINK=16,P9_RSYMLINK,
	P9_TMKNOD=18,P9_RMKNOD,
	P9_TREADLINK=22,P9_RREADLINK,
	P9_TGETATTR=24,P9_RGETATTR,
	P9_TSETATTR=26,P9_RSETATTR,
	P9_TREADDIR=40,P9_RREADDIR,
	P9_TMKDIR=72,P9_RMKDIR,
	P9_TRENAMEAT=74,P9_RRENAMEAT,
	P9_TUNLINKAT=76,P9_RUNLINKAT,
	P9_TVERSION=100,P9_RVERSION,
	P9_TATTACH=104,P9_RATTACH,
	P9_TERROR=106,P9_RERROR,
	P9_TFLUSH=108,P9_RFLUSH,
	P9_TWALK=110,P9_RWALK,
	P9_TREAD=116,P9_RREAD,
	P9_TWRITE=118,P9_RWRITE,
	P9_TCLUNK=120,P9_RCLUNK,
};

#define P9_QTDIR 0x80U
#define P9_QTSYMLINK 0x02U
#define P9_OREAD 0U
#define P9_OWRITE 1U
#define P9_ORDWR 2U
#define P9_AT_REMOVEDIR 0x200U

typedef struct p9_packet{
	uint8_t*data;
	size_t capacity;
	size_t length;
}p9_packet;

typedef struct p9_transport p9_transport;
typedef struct p9_super p9_super;
typedef struct p9_file p9_file;

typedef struct p9_qid{
	uint8_t type;
	uint32_t version;
	uint64_t path;
}p9_qid;

struct p9_transport{
	virtio_device*vdev;
	virtio_queue*vq;
	mutex rpc_lock;
	completion rpc_done;
	spinlock active_lock;
	void*active;
	uint32_t next_fid;
	uint16_t next_tag;
	unsigned refs;
	bool online;
	char tag[P9_MAX_TAG+1];
	p9_transport*next;
};

struct p9_super{
	p9_transport*transport;
	mutex rename_lock;
	uint32_t root_fid;
	uint32_t msize;
};

struct p9_file{
	p9_super*super;
	uint32_t fid;
	p9_qid qid;
	mode_t mode;
	dev_t rdev;
	uint32_t iounit;
	uint64_t size;
	uint64_t dir_offset;
	size_t dir_index;
	bool root;
};

extern int p9_packet_init(p9_packet*packet,uint8_t*data,size_t capacity,uint8_t type,uint16_t tag);
extern int p9_packet_finish(p9_packet*packet);
extern int p9_packet_append(p9_packet*packet,const void*data,size_t length);
extern int p9_packet_u8(p9_packet*packet,uint8_t value);
extern int p9_packet_u16(p9_packet*packet,uint16_t value);
extern int p9_packet_u32(p9_packet*packet,uint32_t value);
extern int p9_packet_u64(p9_packet*packet,uint64_t value);
extern int p9_packet_string(p9_packet*packet,const char*value);
extern int p9_packet_get_u8(const uint8_t*data,size_t length,size_t*offset,uint8_t*out);
extern int p9_packet_get_u16(const uint8_t*data,size_t length,size_t*offset,uint16_t*out);
extern int p9_packet_get_u32(const uint8_t*data,size_t length,size_t*offset,uint32_t*out);
extern int p9_packet_get_u64(const uint8_t*data,size_t length,size_t*offset,uint64_t*out);
extern int p9_packet_get_qid(const uint8_t*data,size_t length,size_t*offset,p9_qid*out);
extern int p9_packet_get_string(const uint8_t*data,size_t length,size_t*offset,const uint8_t**out,size_t*size);
extern int p9_packet_error(const uint8_t*data,size_t length);

extern p9_transport*p9_transport_find(const char*tag);
extern void p9_transport_put(p9_transport*transport);
extern void p9_transport_remove(virtio_device*vdev);
extern int p9_rpc(
	p9_transport*transport,const uint8_t*request,size_t request_length,
	uint8_t*response,size_t response_capacity,size_t*response_length
);
extern uint32_t p9_alloc_fid(p9_transport*transport);
extern void p9_file_init_mount_clone(p9_file*file,p9_super*super,uint32_t fid);
extern bool p9_file_owns_fid(const p9_file*file);
#ifdef CONFIG_FULL_SELFTEST
extern int p9_test_rename_flags(unsigned flags);
#endif

extern int p9_super_mount(filesystem*fs,file*root);
extern int p9_super_umount(filesystem*fs);

#endif
