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

typedef struct gpt_region {
	uint64_t offset;
	size_t size;
} gpt_region;

/* The caller owns fd and serializes writers. Zero sector size detects block
 * geometry or defaults to 512 for a regular file. Errors are -1 with errno.
 * ENODATA means no GPT; EILSEQ means invalid or divergent copies. */
extern int gpt_load(int fd,unsigned sector_size,gpt**out);
extern void gpt_free(gpt*table);
extern size_t gpt_count(const gpt*table);
extern int gpt_get(const gpt*table,size_t index,gpt_entry*entry);
extern int gpt_set_attributes(gpt*table,size_t index,uint64_t attributes);
/* Header and sector-rounded entry array for the selected copy (0 or 1). */
extern int gpt_regions(const gpt*table,unsigned copy,gpt_region*header,gpt_region*entries);
/* A failed commit restores the original bytes. EUCLEAN means the rollback
 * could not be verified. Revert undoes a successful commit on this handle. */
extern int gpt_commit(gpt*table);
extern int gpt_revert(gpt*table);

#endif
