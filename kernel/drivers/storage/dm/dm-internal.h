/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_STORAGE_DM_INTERNAL_H
#define _KERNEL_DRIVERS_STORAGE_DM_INTERNAL_H

#include<defines.h>
#include<kernel/storage/block.h>
#include<kernel/storage/device-mapper.h>

extern int dm_default_key_check_length(const dm_target*target,sector_t length);

typedef struct dm_default_key_state{
	char name[FILE_NAME_MAX],backing[FILE_NAME_MAX];
	sector_t start,length,offset,backing_start;
	dm_default_key_params params;
	bool detached;
	uint64_t handle;
}dm_default_key_state;

extern size_t dm_default_key_states(dm_default_key_state*states,size_t count);
extern int dm_default_key_detach_name(const char*name,dm_default_key_binding*binding,
	dm_default_key_state*state);
extern void dm_default_key_object_changed(void);

static inline size_t dm_target_chunk_bytes(sector_t sectors,size_t left){
	sector_t maximum=(sector_t)(SIZE_MAX/BLOCK_SECTOR_SIZE);
	if(sectors>maximum)sectors=maximum;
	return MIN(left,(size_t)sectors*BLOCK_SECTOR_SIZE);
}

#endif
