/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USERDATA_RESIZE_BUS_H
#define USERDATA_RESIZE_BUS_H

#include <stdbool.h>
#include <stdint.h>
#include <ipcbus.h>

struct resize_mapping {
	char name[64];
	uint64_t instance, start_sector, sectors, iv_offset, dun_start, handle;
	uint32_t sector_size;
	bool detached;
};

struct resize_filesystem {
	uint64_t blocks, mapped_blocks, checkpoint, section_blocks;
	uint8_t uuid[16];
};

int resize_block_info(int bus,const char *path,ipcbus_result *result);
int resize_dm_inspect(int bus,const char *backing,struct resize_mapping *mapping);
int resize_dm_detach(int bus,const struct resize_mapping *mapping);
int resize_dm_rebind(int bus,const struct resize_mapping *mapping,const char *backing,uint64_t sectors);
int resize_dm_length(int bus,const struct resize_mapping *mapping,uint64_t sectors);
int resize_fs_inspect(int bus,uint64_t instance,uint64_t target,struct resize_filesystem *fs);
int resize_fs_apply(int bus,uint64_t instance,uint64_t target,const struct resize_filesystem *fs,
	bool check_only);

#endif
