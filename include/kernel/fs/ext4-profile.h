/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_EXT4_PROFILE_H
#define KERNEL_FS_EXT4_PROFILE_H

#include<stdint.h>
#include<stdbool.h>

#define EXT4_PROFILE_COMPAT_HAS_JOURNAL  0x0004U
#define EXT4_PROFILE_COMPAT_DIR_INDEX    0x0020U

#define EXT4_PROFILE_INCOMPAT_FILETYPE   0x0002U
#define EXT4_PROFILE_INCOMPAT_EXTENTS    0x0040U
#define EXT4_PROFILE_INCOMPAT_64BIT      0x0080U
#define EXT4_PROFILE_INCOMPAT_FLEX_BG    0x0200U

#define EXT4_PROFILE_RO_SPARSE_SUPER     0x0001U
#define EXT4_PROFILE_RO_LARGE_FILE       0x0002U
#define EXT4_PROFILE_RO_HUGE_FILE        0x0008U
#define EXT4_PROFILE_RO_DIR_NLINK        0x0020U
#define EXT4_PROFILE_RO_EXTRA_ISIZE      0x0040U
#define EXT4_PROFILE_RO_METADATA_CSUM    0x0400U

#define EXT4_PROFILE_INSTALL_COMPAT \
	(EXT4_PROFILE_COMPAT_HAS_JOURNAL|EXT4_PROFILE_COMPAT_DIR_INDEX)
#define EXT4_PROFILE_INSTALL_INCOMPAT \
	(EXT4_PROFILE_INCOMPAT_FILETYPE|EXT4_PROFILE_INCOMPAT_EXTENTS|\
	EXT4_PROFILE_INCOMPAT_64BIT|EXT4_PROFILE_INCOMPAT_FLEX_BG)
#define EXT4_PROFILE_INSTALL_RO_COMPAT \
	(EXT4_PROFILE_RO_SPARSE_SUPER|EXT4_PROFILE_RO_LARGE_FILE|\
	EXT4_PROFILE_RO_HUGE_FILE|EXT4_PROFILE_RO_DIR_NLINK|\
	EXT4_PROFILE_RO_EXTRA_ISIZE|EXT4_PROFILE_RO_METADATA_CSUM)

/* The one feature set accepted for writable automatic-install volumes. */
typedef struct ext4_write_profile{
	const char*name;
	uint32_t compat;
	uint32_t incompat;
	uint32_t ro_compat;
	const char*mount_options;
}ext4_write_profile;

const ext4_write_profile*ext4_install_profile(void);
bool ext4_write_profile_matches(const ext4_write_profile*profile,
	uint32_t compat,uint32_t incompat,uint32_t ro_compat);

#endif
