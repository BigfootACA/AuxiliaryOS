/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USERDATA_RESIZE_BUS_H
#define USERDATA_RESIZE_BUS_H

#include <stdbool.h>
#include <stdint.h>

struct resize_mapping {
	uint64_t instance, backing, start_sector, sectors, iv_offset, dun_start;
	uint32_t sector_size, flags;
};

struct resize_filesystem {
	uint64_t blocks, mapped_blocks, checkpoint, section_blocks;
	uint8_t uuid[16];
};

int resize_dm_inspect(int bus,const char *path,struct resize_mapping *mapping);
int resize_dm_detach(int bus,const char *path,uint64_t instance,uint64_t *lease);
int resize_dm_rebind(int bus,const char *path,uint64_t lease,uint64_t backing,uint64_t sectors);
int resize_dm_length(int bus,const char *path,uint64_t instance,uint64_t sectors);
int resize_fs_inspect(int bus,uint64_t instance,uint64_t target,struct resize_filesystem *fs);
int resize_fs_apply(int bus,uint64_t instance,uint64_t target,const struct resize_filesystem *fs,
	bool check_only);

#endif
