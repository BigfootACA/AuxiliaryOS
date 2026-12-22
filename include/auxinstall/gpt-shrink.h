/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_GPT_SHRINK_H
#define AUXINSTALL_GPT_SHRINK_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define AUX_GPT_SHRINK_SNAPSHOT_MAGIC "AUXGPTS1"
#define AUX_GPT_SHRINK_SNAPSHOT_VERSION 2U
#define AUX_GPT_SHRINK_SNAPSHOT_MAX (64U * 1024U * 1024U)

struct aux_gpt_shrink_plan;

/* API contract: the caller must independently establish the filesystem's
 * durable inclusive end before planning, and must retain exclusive writer
 * ownership from planning through commit or restore. No production caller is
 * currently in-tree; the existing users are test fixtures. The library only
 * changes GPT metadata and never determines filesystem size itself. Its
 * verification reads use ordinary pread()/pwrite() through the file's normal
 * cache. They do not promise raw or O_DIRECT cache-bypassing readback; callers
 * needing media-level verification must arrange an appropriate raw/O_DIRECT
 * path or cache invalidation themselves. */

/* The buffers are borrowed from the plan or decoded snapshot and contain the
 * complete raw sectors captured before the entry-only transaction. fs_end_lba
 * is the inclusive filesystem end supplied by its owner; the owner must keep
 * that durable evidence before resuming from a snapshot. generation is
 * informational metadata from the caller. The owner must keep exclusive
 * writer access from build and journal persistence through commit or restore;
 * the library rechecks the live GPT layout and bytes before writing. */
struct aux_gpt_shrink_journal {
	uint16_t version;
	uint64_t generation;
	unsigned sector_size;
	uint8_t disk_guid[16];
	uint8_t userdata_guid[16];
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

struct aux_gpt_shrink_current_copy {
	bool valid;
	/* Both copies must carry their live GPT geometry even when valid is false;
	 * buffers may be NULL for an unavailable copy. */
	uint64_t header_offset;
	uint64_t entries_offset;
	size_t header_bytes;
	size_t entries_bytes;
	const uint8_t *header;
	const uint8_t *entries;
};

struct aux_gpt_shrink_current {
	unsigned sector_size;
	struct aux_gpt_shrink_current_copy copy[2];
};

enum aux_gpt_shrink_recovery_state {
	AUX_GPT_SHRINK_RECOVERY_OLD = 1,
	AUX_GPT_SHRINK_RECOVERY_NEW,
	AUX_GPT_SHRINK_RECOVERY_ROLLBACK,
	AUX_GPT_SHRINK_RECOVERY_ROLLFORWARD,
};

struct aux_gpt_shrink_recovery {
	enum aux_gpt_shrink_recovery_state state;
	struct aux_gpt_shrink_current_copy write[2];
	bool owned[2];
};

/* Build an entry-only userdata shrink transaction. fs_end_lba is inclusive;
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

/* Encode and validate every journal field, including fs_end_lba, plus the
 * embedded GPT headers and entry arrays. The v2 snapshot rejects records whose
 * embedded GPT geometry, CRCs, LBAs or partition identities are inconsistent. */
extern int aux_gpt_shrink_snapshot_encode(
	const struct aux_gpt_shrink_journal *journal,uint8_t **out,size_t *size);
/* Inspect only a bounded staging prefix (normally one 4 KiB page). It never
 * parses beyond page_size and returns the complete encoded record length so
 * the owner can fetch the remaining bytes. */
extern int aux_gpt_shrink_snapshot_size(const void *page,size_t page_size,
	size_t *record_size);
extern int aux_gpt_shrink_snapshot_decode(const void *data,size_t size,
	struct aux_gpt_shrink_journal *journal);
extern void aux_gpt_shrink_snapshot_free(struct aux_gpt_shrink_journal *journal);
/* Pure classification after validating both the snapshot and live-copy
 * geometry/offsets. current copy buffers are borrowed. Each write[i] result
 * uses the validated live offsets: owned[i] marks an allocated rollforward
 * copy that recovery_free() releases, while owned[i] == false points into the
 * snapshot and remains borrowed. Callers must apply each write in entries,
 * header, flush, readback order, stop on failure, reopen the disk and rerun
 * recovery; multi-sector updates are not assumed atomic. Keep exclusive writer
 * ownership and preserve the failed phase and errno in the owner, including
 * failed undo; this library returns errors and keeps no persistent log. */
extern int aux_gpt_shrink_recover(
	const struct aux_gpt_shrink_journal *snapshot,
	const struct aux_gpt_shrink_current *current,
	struct aux_gpt_shrink_recovery *recovery);
extern void aux_gpt_shrink_recovery_free(
	struct aux_gpt_shrink_recovery *recovery);

#endif
