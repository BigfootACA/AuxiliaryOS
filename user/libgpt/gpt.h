/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _USER_GPT_H
#define _USER_GPT_H

#include<stddef.h>
#include<stdint.h>

typedef struct gpt gpt;

typedef struct gpt_entry {
	uint8_t type[16],guid[16];
	uint64_t first_lba,last_lba,attributes;
	char name[109];
} gpt_entry;
typedef int (*gpt_change_fn)(const gpt_entry*before,const gpt_entry*after,void*data);

typedef struct gpt_region {
	uint64_t offset;
	size_t size;
} gpt_region;

#define GPT_LOAD_DEGRADED 1U
#define GPT_STATUS_PRIMARY_VALID 1U
#define GPT_STATUS_BACKUP_VALID 2U
#define GPT_STATUS_DIVERGED 4U
#define GPT_STATUS_HYBRID 8U
#define GPT_COPY_PRIMARY 0U
#define GPT_COPY_BACKUP 1U
#define GPT_CREATE_REPLACE_MBR 1U

/* The caller owns fd and serializes writers. Zero sector size detects block
 * geometry or defaults to 512 for a regular file. Errors are -1 with errno.
 * ENODATA means no GPT; EILSEQ means invalid or divergent copies. */
extern int gpt_load(int fd,unsigned sector_size,gpt**out);
/* Repair one torn GPT copy from the other when exactly one copy is valid. */
extern int gpt_load_recover(int fd,unsigned sector_size,gpt**out);
/* Repair divergent copies from the journal-selected source copy. */
extern int gpt_load_recover_prefer(int fd,unsigned sector_size,
	unsigned preferred_copy,gpt**out);
extern void gpt_free(gpt*table);
extern size_t gpt_count(const gpt*table);
extern int gpt_get(const gpt*table,size_t index,gpt_entry*entry);
extern int gpt_get_disk_guid(const gpt*table,uint8_t guid[16]);
extern int gpt_get_geometry(const gpt*table,unsigned*sector,uint64_t*blocks,
	uint64_t*first_usable,uint64_t*last_usable,uint32_t*count,uint32_t*stride);
extern int gpt_foreach_change(const gpt*table,gpt_change_fn fn,void*data);
extern int gpt_set_attributes(gpt*table,size_t index,uint64_t attributes);
/* Entry changes are staged until commit. Names are UTF-8, encoded on disk as
 * at most 36 UTF-16 code units. Validation checks bounds, overlap, unique
 * GUIDs and starting alignment for new or moved entries, which defaults to one MiB. */
extern int gpt_set_entry(gpt*table,size_t index,const gpt_entry*entry);
extern int gpt_set_last_lba(gpt*table,size_t index,uint64_t last_lba);
extern int gpt_delete_entry(gpt*table,size_t index);
/* Alignment is in bytes and must be a nonzero multiple of the sector size. */
extern int gpt_set_alignment(gpt*table,uint64_t bytes);
extern int gpt_validate(const gpt*table);
extern int gpt_discard(gpt*table);
/* Degraded loading selects a valid primary in preference to the backup.
 * A divergent or missing copy cannot be committed until repair is staged;
 * select the desired source explicitly when both copies are valid. */
extern int gpt_load_ex(int fd,unsigned sector_size,unsigned flags,gpt**out,unsigned*status);
extern int gpt_repair(gpt*table,unsigned source_copy);
/* Creation is staged, including the protective MBR; it refuses hybrid MBRs.
 * Replacing an existing partitioned MBR requires GPT_CREATE_REPLACE_MBR. */
extern int gpt_create(int fd,unsigned sector_size,const uint8_t disk_guid[16],gpt**out);
extern int gpt_create_ex(int fd,unsigned sector_size,const uint8_t disk_guid[16],unsigned flags,gpt**out);
/* Header and sector-rounded entry array for the selected copy (0 or 1). */
extern int gpt_regions(const gpt*table,unsigned copy,gpt_region*header,gpt_region*entries);
/* A failed commit restores the original bytes. EUCLEAN means the rollback
 * could not be verified. Revert undoes a successful commit on this handle. */
extern int gpt_commit(gpt*table);
extern int gpt_check_commit(gpt*table);
extern int gpt_revert(gpt*table);

#endif
