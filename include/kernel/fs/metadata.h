/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_METADATA_H
#define KERNEL_FS_METADATA_H

#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>
#include<kernel/fs/filesystem.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef enum file_metadata_field{
	FILE_METADATA_MODE=1U<<0,
	FILE_METADATA_ACCESS=1U<<1,
	FILE_METADATA_MODIFY=1U<<2,
	FILE_METADATA_BIRTH=1U<<3,
	FILE_METADATA_ATTRIBUTES=1U<<4,
	FILE_METADATA_ALLOCATION=1U<<5,
	FILE_METADATA_ALL=(1U<<6)-1,
}file_metadata_field;

typedef enum file_attribute{
	FILE_ATTRIBUTE_READ_ONLY=1U<<0,
	FILE_ATTRIBUTE_HIDDEN=1U<<1,
	FILE_ATTRIBUTE_SYSTEM=1U<<2,
	FILE_ATTRIBUTE_ARCHIVE=1U<<3,
	FILE_ATTRIBUTE_ALL=(1U<<4)-1,
}file_attribute;

/* fields selects a write request; getters separately advertise writable fields. */
struct file_metadata{
	file_metadata_field fields;
	file_metadata_field settable;
	mode_t mode;
	file_times times;
	int64_t birth;
	uint64_t birth_nsec;
	file_attribute attributes;
	file_attribute settable_attributes;
	/* Actual allocated data storage; immutable through metadata updates. */
	uint64_t allocated_size;
};

extern int file_get_metadata(file*fo,file_metadata*metadata);
/* Internal stat paths may reuse metadata without running the LSM hook twice. */
extern int file_get_metadata_raw(file*fo,file_metadata*metadata);
extern int file_check_metadata(file*fo,const file_metadata*metadata);
extern int file_set_metadata(file*fo,const file_metadata*metadata);
extern int filesystem_get_label(filesystem*fs,char*label,size_t capacity);
extern int filesystem_set_label(filesystem*fs,const char*label);

#ifdef __cplusplus
}
#endif

#endif
