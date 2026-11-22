/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_ISO9660_ISO9660_H
#define KERNEL_FS_ISO9660_ISO9660_H

#include"../optical/optical.h"

typedef enum iso_volume_descriptor{
	ISO_BOOT_DESCRIPTOR=0,
	ISO_PRIMARY_DESCRIPTOR=1,
	ISO_SUPPLEMENTARY_DESCRIPTOR=2,
	ISO_TERMINATING_DESCRIPTOR=255,
}iso_volume_descriptor;

typedef enum iso_layout{
	ISO_SECTOR_SIZE=2048,
	ISO_DESCRIPTOR_START=16,
	ISO_RECORD_HEADER=33,
	ISO_RECORD_MINIMUM=34,
	ISO_RECORD_MAXIMUM=255,
	ISO_VOLUME_LABEL=40,
	ISO_VOLUME_BLOCKS=80,
	ISO_VOLUME_ESCAPE=88,
	ISO_VOLUME_BLOCK_SIZE=128,
	ISO_VOLUME_ROOT=156,
	ISO_LABEL_LENGTH=32,
	ISO_CONTINUATION_LIMIT=65536,
	ISO_MULTI_EXTENT_LIMIT=100,
	ISO_SUSP_DEPTH=8,
}iso_layout;

typedef enum iso_record_flags{
	ISO_RECORD_HIDDEN=1,
	ISO_RECORD_DIRECTORY=2,
	ISO_RECORD_ASSOCIATED=4,
	ISO_RECORD_MULTI_EXTENT=128,
}iso_record_flags;

typedef struct iso_record{
	uint8_t length;
	uint8_t attributes;
	uint8_t extent[8];
	uint8_t size[8];
	uint8_t timestamp[7];
	uint8_t flags;
	uint8_t unit;
	uint8_t gap;
	uint8_t volume[4];
	uint8_t name_length;
	uint8_t name[];
}__attribute__((packed))iso_record;

static_assert(sizeof(iso_record)==ISO_RECORD_HEADER,"ISO9660 directory record layout");

typedef struct iso_volume{
	bool joliet;
	bool rock_ridge;
	uint8_t susp_skip;
}iso_volume;

typedef struct iso_rock_ridge{
	char name[FILE_NAME_MAX];
	char link[FILE_PATH_MAX];
	bool named;
	bool linked;
	bool relocated;
	bool mode_valid;
	mode_t mode;
	dev_t rdev;
	bool device_valid;
	uid_t uid;
	gid_t gid;
	bool owner_valid;
	uint64_t child;
	bool child_valid;
	file_times times;
	int64_t birth;
	bool times_valid;
}iso_rock_ridge;

extern int iso_record_read(optical_super*super,uint64_t location,uint8_t raw[ISO_RECORD_MAXIMUM]);
extern int iso_block_offset(optical_super *super, uint64_t block,
			    uint64_t *offset);
extern int iso_load(optical_super*super,uint64_t location,optical_node**node);
extern int iso_load_entry(optical_node*directory,uint64_t location,optical_node**node);
extern int iso_next(optical_node*directory,uint64_t*cursor,optical_entry*entry);
extern int iso_name(optical_super*super,const iso_record*record,char*name,size_t capacity);
extern int iso_rock_parse(optical_super*super,const iso_record*record,iso_rock_ridge*result);
extern int64_t iso_timestamp(const uint8_t*timestamp);

#endif
