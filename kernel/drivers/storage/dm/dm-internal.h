/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_STORAGE_DM_INTERNAL_H
#define _KERNEL_DRIVERS_STORAGE_DM_INTERNAL_H

#include<defines.h>
#include<kernel/storage/block.h>
#include<kernel/storage/device-mapper.h>

extern int dm_default_key_check_length(const dm_target*target,sector_t length);
extern bool dm_disk_is_default_key(gendisk*disk);
extern int dm_target_default_key_transfer(dm_target*target,dm_default_key_binding*binding);
extern void dm_default_key_key_free(blk_crypto_key**key);
#ifdef CONFIG_FULL_SELFTEST
extern void dm_default_key_test_key_created(void);
extern void dm_default_key_test_key_stats(unsigned*created,unsigned*freed,unsigned*zeroed);
extern void dm_default_key_test_key_stats_reset(void);
extern void dm_test_set_teardown_wait_hook(void(*hook)(void));
#else
static inline void dm_default_key_test_key_created(void){}
static inline void dm_test_set_teardown_wait_hook(void(*hook)(void)){(void)hook;}
#endif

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

#ifdef CONFIG_FULL_SELFTEST
extern void dm_test_set_add_disk_error(int error);
#endif

#endif
