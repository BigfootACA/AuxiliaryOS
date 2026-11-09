/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "dm-selftest"
#include<defines.h>
#include<errno.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/dm/dm-internal.h"

static int dm_selftest(void){
	sector_t sectors=(sector_t)1U<<55;
	size_t chunk=dm_target_chunk_bytes(sectors,BLOCK_SECTOR_SIZE);
	if(chunk!=BLOCK_SECTOR_SIZE)return EIO;
	return 0;
}

REGISTER_DRIVER_SELFTEST(dm,"dm","Device mapper split length",dm_selftest,SELFTEST_DEFAULT);
