/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux compatible mount ABI.
 */

#ifndef _SYS_MOUNT_H
#define _SYS_MOUNT_H
#include<stdint.h>

/* fs-independent flags from include/uapi/linux/mount.h */
#define MS_RDONLY       1UL
#define MS_NOSUID       2UL
#define MS_NODEV        4UL
#define MS_NOEXEC       8UL
#define MS_SYNCHRONOUS  16UL
#define MS_REMOUNT      32UL
#define MS_MANDLOCK     64UL
#define MS_DIRSYNC      128UL
#define MS_NOSYMFOLLOW  256UL
#define MS_NOATIME      1024UL
#define MS_NODIRATIME   2048UL
#define MS_BIND         4096UL
#define MS_MOVE         8192UL
#define MS_REC          16384UL
#define MS_VERBOSE      32768UL
#define MS_SILENT       32768UL
#define MS_POSIXACL     (1UL<<16)
#define MS_UNBINDABLE   (1UL<<17)
#define MS_PRIVATE      (1UL<<18)
#define MS_SLAVE        (1UL<<19)
#define MS_SHARED       (1UL<<20)
#define MS_RELATIME     (1UL<<21)
#define MS_KERNMOUNT    (1UL<<22)
#define MS_I_VERSION    (1UL<<23)
#define MS_STRICTATIME  (1UL<<24)
#define MS_LAZYTIME     (1UL<<25)
#define MS_SUBMOUNT     (1UL<<26)
#define MS_NOREMOTELOCK (1UL<<27)
#define MS_NOSEC        (1UL<<28)
#define MS_BORN         (1UL<<29)
#define MS_ACTIVE       (1UL<<30)
#define MS_NOUSER       (1UL<<31)

#define MS_RMT_MASK (MS_RDONLY|MS_SYNCHRONOUS|MS_MANDLOCK|MS_I_VERSION|MS_LAZYTIME)
#define MS_MGC_VAL 0xc0ed0000UL
#define MS_MGC_MSK 0xffff0000UL

#define MNT_FORCE       1
#define MNT_DETACH      2
#define MNT_EXPIRE      4
#define UMOUNT_NOFOLLOW 8

/* Linux mount-information ABI used by statmount(2) and listmount(2). */
struct statmount{
	uint32_t size;
	uint32_t mnt_opts;
	uint64_t mask;
	uint32_t sb_dev_major;
	uint32_t sb_dev_minor;
	uint64_t sb_magic;
	uint32_t sb_flags;
	uint32_t fs_type;
	uint64_t mnt_id;
	uint64_t mnt_parent_id;
	uint32_t mnt_id_old;
	uint32_t mnt_parent_id_old;
	uint64_t mnt_attr;
	uint64_t mnt_propagation;
	uint64_t mnt_peer_group;
	uint64_t mnt_master;
	uint64_t propagate_from;
	uint32_t mnt_root;
	uint32_t mnt_point;
	uint64_t mnt_ns_id;
	uint32_t fs_subtype;
	uint32_t sb_source;
	uint32_t opt_num;
	uint32_t opt_array;
	uint32_t opt_sec_num;
	uint32_t opt_sec_array;
	uint64_t supported_mask;
	uint32_t mnt_uidmap_num;
	uint32_t mnt_uidmap;
	uint32_t mnt_gidmap_num;
	uint32_t mnt_gidmap;
	uint64_t __spare2[43];
	char str[];
};

struct mnt_id_req{
	uint32_t size;
	union{
		uint32_t mnt_ns_fd;
		uint32_t mnt_fd;
	};
	uint64_t mnt_id;
	uint64_t param;
	uint64_t mnt_ns_id;
};

static_assert(sizeof(struct statmount)==512,"Linux statmount ABI size mismatch");
static_assert(sizeof(struct mnt_id_req)==32,"Linux mnt_id_req ABI size mismatch");

#define MNT_ID_REQ_SIZE_VER0 24
#define MNT_ID_REQ_SIZE_VER1 32

#define STATMOUNT_SB_BASIC       0x00000001U
#define STATMOUNT_MNT_BASIC      0x00000002U
#define STATMOUNT_PROPAGATE_FROM 0x00000004U
#define STATMOUNT_MNT_ROOT       0x00000008U
#define STATMOUNT_MNT_POINT      0x00000010U
#define STATMOUNT_FS_TYPE        0x00000020U
#define STATMOUNT_MNT_NS_ID      0x00000040U
#define STATMOUNT_MNT_OPTS       0x00000080U
#define STATMOUNT_FS_SUBTYPE     0x00000100U
#define STATMOUNT_SB_SOURCE      0x00000200U
#define STATMOUNT_OPT_ARRAY      0x00000400U
#define STATMOUNT_OPT_SEC_ARRAY  0x00000800U
#define STATMOUNT_SUPPORTED_MASK 0x00001000U
#define STATMOUNT_MNT_UIDMAP     0x00002000U
#define STATMOUNT_MNT_GIDMAP     0x00004000U

#define LSMT_ROOT         UINT64_MAX
#define LISTMOUNT_REVERSE (1U<<0)
#define STATMOUNT_BY_FD   0x00000001U

#define MOUNT_ATTR_RDONLY      0x00000001ULL
#define MOUNT_ATTR_NOSUID      0x00000002ULL
#define MOUNT_ATTR_NODEV       0x00000004ULL
#define MOUNT_ATTR_NOEXEC      0x00000008ULL
#define MOUNT_ATTR__ATIME      0x00000070ULL
#define MOUNT_ATTR_RELATIME    0x00000000ULL
#define MOUNT_ATTR_NOATIME     0x00000010ULL
#define MOUNT_ATTR_STRICTATIME 0x00000020ULL
#define MOUNT_ATTR_NODIRATIME  0x00000080ULL
#define MOUNT_ATTR_IDMAP       0x00100000ULL
#define MOUNT_ATTR_NOSYMFOLLOW 0x00200000ULL

#ifdef USER
extern int mount(
	const char*source,const char*target,const char*filesystemtype,
	unsigned long mountflags,const void*data
);
extern int umount(const char*target);
extern int umount2(const char*target,int flags);
extern int pivot_root(const char*new_root,const char*put_old);
extern int statmount(
	const struct mnt_id_req*req,struct statmount*buf,
	size_t bufsize,unsigned int flags
);
extern ssize_t listmount(
	const struct mnt_id_req*req,uint64_t*mnt_ids,
	size_t nr_mnt_ids,unsigned int flags
);
#endif

#endif
