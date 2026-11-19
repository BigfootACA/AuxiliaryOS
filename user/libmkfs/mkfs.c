/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"mkfs.h"

static const mkfs_backend ext4_autoinstall={
	.name="ext4",
	.profile="autoinstall",
	.mount_options="rw,data=ordered",
	.capabilities=MKFS_CAP_FORMAT|MKFS_CAP_RESIZE|
		MKFS_CAP_METADATA_CSUM|MKFS_CAP_JOURNAL,
};

static const mkfs_backend exfat_default={
	.name="exfat",
	.profile="default",
	.mount_options="rw",
	.capabilities=MKFS_CAP_FORMAT,
};

static const mkfs_backend f2fs_default={
	.name="f2fs",
	.profile="default",
	.mount_options="rw",
	.capabilities=MKFS_CAP_FORMAT,
};

const mkfs_backend*mkfs_backend_get(enum mkfs_format format,
enum mkfs_profile profile){
	if(format==MKFS_FORMAT_EXT4&&profile==MKFS_PROFILE_EXT4_AUTOINSTALL)
		return &ext4_autoinstall;
	if(format==MKFS_FORMAT_EXT4&&profile==MKFS_PROFILE_LINUX_ONLY)
		return NULL;
	if(format==MKFS_FORMAT_EXFAT&&profile==MKFS_PROFILE_DEFAULT)
		return &exfat_default;
	if(format==MKFS_FORMAT_F2FS&&profile==MKFS_PROFILE_DEFAULT)
		return &f2fs_default;
	return NULL;
}

const char*mkfs_mount_options(enum mkfs_format format,enum mkfs_profile profile){
	const mkfs_backend*backend=mkfs_backend_get(format,profile);
	return backend?backend->mount_options:"";
}

uint32_t mkfs_capabilities(enum mkfs_format format,enum mkfs_profile profile){
	const mkfs_backend*backend=mkfs_backend_get(format,profile);
	return backend?backend->capabilities:0;
}
