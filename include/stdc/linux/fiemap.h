/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _UAPI_LINUX_FIEMAP_H
#define _UAPI_LINUX_FIEMAP_H

#include<linux/types.h>
#include<sys/ioctl.h>

struct fiemap_extent{
	__u64 fe_logical;
	__u64 fe_physical;
	__u64 fe_length;
	__u64 fe_reserved64[2];
	__u32 fe_flags;
	__u32 fe_reserved[3];
};

struct fiemap{
	__u64 fm_start;
	__u64 fm_length;
	__u32 fm_flags;
	__u32 fm_mapped_extents;
	__u32 fm_extent_count;
	__u32 fm_reserved;
	struct fiemap_extent fm_extents[];
};

#define FIEMAP_MAX_OFFSET (~0ULL)

#define FIEMAP_FLAG_SYNC 0x00000001U
#define FIEMAP_FLAG_XATTR 0x00000002U
#define FIEMAP_FLAG_CACHE 0x00000004U
#define FIEMAP_FLAGS_COMPAT (FIEMAP_FLAG_SYNC|FIEMAP_FLAG_XATTR)

#define FIEMAP_EXTENT_LAST 0x00000001U
#define FIEMAP_EXTENT_UNKNOWN 0x00000002U
#define FIEMAP_EXTENT_DELALLOC 0x00000004U
#define FIEMAP_EXTENT_ENCODED 0x00000008U
#define FIEMAP_EXTENT_DATA_ENCRYPTED 0x00000080U
#define FIEMAP_EXTENT_NOT_ALIGNED 0x00000100U
#define FIEMAP_EXTENT_DATA_INLINE 0x00000200U
#define FIEMAP_EXTENT_DATA_TAIL 0x00000400U
#define FIEMAP_EXTENT_UNWRITTEN 0x00000800U
#define FIEMAP_EXTENT_MERGED 0x00001000U
#define FIEMAP_EXTENT_SHARED 0x00002000U

#define FS_IOC_FIEMAP _IOWR('f',11,struct fiemap)

#endif
