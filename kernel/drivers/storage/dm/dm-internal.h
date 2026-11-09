/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_STORAGE_DM_INTERNAL_H
#define _KERNEL_DRIVERS_STORAGE_DM_INTERNAL_H

#include<defines.h>
#include<kernel/storage/block.h>

static inline size_t dm_target_chunk_bytes(sector_t sectors,size_t left){
	sector_t maximum=(sector_t)(SIZE_MAX/BLOCK_SECTOR_SIZE);
	if(sectors>maximum)sectors=maximum;
	return MIN(left,(size_t)sectors*BLOCK_SECTOR_SIZE);
}

#endif
