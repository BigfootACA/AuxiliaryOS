/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef LIBMKFS_FORMATTER_H
#define LIBMKFS_FORMATTER_H

#include<stddef.h>
#include<stdint.h>

enum mkfs_fs_type{
	MKFS_FS_EXT4=1,
	MKFS_FS_EXFAT,
	MKFS_FS_F2FS,
};

enum mkfs_fs_profile{
	MKFS_FS_PROFILE_UNSPECIFIED=0,
	MKFS_FS_PROFILE_EXT4_AUTOINSTALL,
	MKFS_FS_PROFILE_ANDROID_STOCK,
	MKFS_FS_PROFILE_ANDROID_METADATA_CSUM,
	MKFS_FS_PROFILE_EXFAT,
	MKFS_FS_PROFILE_F2FS,
};

#define MKFS_PROFILE_BIT(profile) (UINT64_C(1)<<(profile))
#define MKFS_SUPPORT_FORMAT (1U<<0)
#define MKFS_SUPPORT_GROW   (1U<<1)
#define MKFS_SUPPORT_SHRINK (1U<<2)

typedef struct mkfs_format_options{
	size_t struct_size;
	enum mkfs_fs_type filesystem;
	enum mkfs_fs_profile profile;
	uint64_t size_bytes;
	/* Canonical partition range supplied by the installer policy. */
	uint64_t target_start_bytes;
	uint64_t target_size_bytes;
	uint64_t reserved[2];
}mkfs_format_options;

typedef struct mkfs_format_info{
	size_t struct_size;
	uint64_t supported_profiles;
	uint32_t capabilities;
	uint32_t reserved;
}mkfs_format_info;

/* UNSPECIFIED queries the profile mask; capabilities apply to a selected profile.
 * struct_size must include supported_profiles. Only complete fields within the
 * caller's buffer are written; absent fields are left untouched. */
extern int mkfs_query(enum mkfs_fs_type filesystem,enum mkfs_fs_profile profile,
	mkfs_format_info*info);

/* Returned strings have static lifetime; the caller must specify a profile. */
extern int mkfs_mount_policy(enum mkfs_fs_type filesystem,enum mkfs_fs_profile profile,
	const char**mount_type,const char**mount_options);

/* size_bytes is block-aligned, or zero to use the whole target partition.
 * target_start_bytes/target_size_bytes identify the allowed partition range
 * and must match the kernel partition and the open descriptor exactly.
 * struct_size must include profile and describe allocated caller memory.
 * Missing bytes are zero; nonzero reserved bytes yield -EINVAL and
 * any unknown extension size yields -E2BIG without reading that extension.
 * A caller retains fd ownership; these functions never mount or close it.
 * On failure they return negative errno and optionally write a message to
 * error_buffer. */
extern int mkfs_format_fd(int fd,const mkfs_format_options*options,
	char*error_buffer,size_t error_buffer_size);
/* The caller must ensure that the filesystem is clean and unmounted, and
 * keep the device exclusively held for the duration of the operation. */
extern int mkfs_grow_fd(int fd,const mkfs_format_options*options,
	char*error_buffer,size_t error_buffer_size);

#endif
