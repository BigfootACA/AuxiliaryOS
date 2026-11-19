/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef LIBMKFS_MKFS_H
#define LIBMKFS_MKFS_H

#include<stdint.h>

enum mkfs_format{
	MKFS_FORMAT_EXT4,
	MKFS_FORMAT_EXFAT,
	MKFS_FORMAT_F2FS,
};

enum mkfs_profile{
	MKFS_PROFILE_DEFAULT,
	MKFS_PROFILE_LINUX_ONLY,
	MKFS_PROFILE_EXT4_AUTOINSTALL,
};

enum mkfs_capability{
	MKFS_CAP_FORMAT=1U<<0,
	MKFS_CAP_RESIZE=1U<<1,
	MKFS_CAP_METADATA_CSUM=1U<<2,
	MKFS_CAP_JOURNAL=1U<<3,
};

typedef struct mkfs_backend{
	const char*name;
	const char*profile;
	const char*mount_options;
	uint32_t capabilities;
	int(*format)(int fd,const void*options);
	int(*resize)(int fd);
}mkfs_backend;

const mkfs_backend*mkfs_backend_get(enum mkfs_format format,
	enum mkfs_profile profile);
const char*mkfs_mount_options(enum mkfs_format format,enum mkfs_profile profile);
uint32_t mkfs_capabilities(enum mkfs_format format,enum mkfs_profile profile);

#endif
