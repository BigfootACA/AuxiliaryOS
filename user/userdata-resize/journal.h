/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USERDATA_RESIZE_JOURNAL_H
#define USERDATA_RESIZE_JOURNAL_H

#include "state.h"

/* GPT digests cover the checked primary/backup headers and entry arrays.
 * No key or key identifier is persisted. Sector positions are in 512-byte
 * units, independently of the native GPT sector size.
 */
struct userdata_resize_intent {
	struct userdata_resize_record record;
	uint64_t start_sector, iv_offset, dun_start;
	uint32_t disk_sector_size, dm_sector_size, dm_flags;
	uint32_t old_gpt_crc[3], new_gpt_crc[3];
	uint8_t disk_guid[16], part_guid[16], fs_uuid[16];
};

/* dir is an open directory on durable media outside the resized volume.
 * The partmgr writer lock must cover all reads and replacement of intent.
 */
int userdata_resize_intent_load(int dir,struct userdata_resize_intent *intent);
int userdata_resize_intent_save(int dir,const struct userdata_resize_intent *intent);

#endif
