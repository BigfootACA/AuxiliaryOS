/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_GPT_SHRINK_H
#define AUXINSTALL_GPT_SHRINK_H

#include <stddef.h>
#include <stdint.h>

struct aux_gpt_shrink_plan;

/* These buffers are borrowed from the plan and contain the complete raw
 * sectors captured before the entry-only transaction. fs_end_lba is the
 * inclusive filesystem end supplied by its owner. The owner must keep
 * exclusive writer access from build and journal persistence through commit
 * or restore; the library rechecks the live GPT layout and bytes before
 * writing. */
struct aux_gpt_shrink_journal {
	unsigned sector_size;
	uint64_t old_userdata_last_lba;
	uint64_t new_userdata_last_lba;
	uint64_t fs_end_lba;
	uint32_t entry_count;
	uint32_t entry_size;
	uint64_t primary_header_offset;
	uint64_t primary_entries_offset;
	uint64_t backup_header_offset;
	uint64_t backup_entries_offset;
	size_t header_bytes;
	size_t entries_bytes;
	const uint8_t *primary_header;
	const uint8_t *primary_entries;
	const uint8_t *backup_header;
	const uint8_t *backup_entries;
};

/* Build an entry-only userdata shrink transaction.  fs_end_lba is inclusive;
 * no filesystem or partition contents are modified by this API. The original
 * partition map and validated GPT copies are checked before a plan is
 * published. Block devices must expose a power-of-two physical sector that
 * divides the aligned 1 MiB exclusive end with zero alignment offset. */
extern int aux_gpt_shrink_build(int fd,uint64_t fs_end_lba,
	uint64_t new_userdata_last_lba,struct aux_gpt_shrink_plan **out);
extern int aux_gpt_shrink_journal(const struct aux_gpt_shrink_plan *plan,
	struct aux_gpt_shrink_journal *journal);
/* Commit validates the live disk geometry, protective MBR and original GPT
 * bytes, then writes backup GPT entries/header first and primary next, with
 * flush and readback for each copy. Requires exclusive writer ownership. */
extern int aux_gpt_shrink_commit(struct aux_gpt_shrink_plan *plan);
/* Restore the exact raw GPT bytes captured by aux_gpt_shrink_journal(). The
 * live disk geometry, protective MBR (hybrid media refused) and each GPT
 * header are validated before any write; valid conflicting layouts and an
 * unexplained NEW-primary/OLD-backup split are rejected. Repairs write entries
 * then header, flush, read back and leave a sole valid copy untouched until a
 * peer is durable. Requires exclusive writer ownership. */
extern int aux_gpt_shrink_restore(int fd,
	const struct aux_gpt_shrink_journal *journal);
extern void aux_gpt_shrink_free(struct aux_gpt_shrink_plan *plan);

#endif
