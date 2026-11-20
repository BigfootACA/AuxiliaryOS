/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_LIBINSTALL_WRITER_H
#define AUXILIARYOS_USER_LIBINSTALL_WRITER_H

#include<install-stream.h>
#include<install-partition.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

/* The writer buffers at most 1 MiB for a read-modify-write operation. */
#define INSTALL_WRITER_BLOCK_MAX (1024U*1024U)

typedef enum install_writer_status{
	INSTALL_WRITER_OK=0,
	INSTALL_WRITER_INVALID,
	INSTALL_WRITER_POLICY,
	INSTALL_WRITER_BOUNDS,
	INSTALL_WRITER_SOURCE,
	INSTALL_WRITER_TARGET,
	INSTALL_WRITER_VERIFY,
	INSTALL_WRITER_STORAGE,
	INSTALL_WRITER_ROLLBACK_FAILED,
}install_writer_status;

typedef void(*install_writer_progress_fn)(void*opaque,
	uint64_t done,uint64_t total);

typedef struct install_writer_options{
	int source_fd;
	const char *target_path;
	const char *expected_label;
	const uint8_t *expected_unique_guid;
	uint64_t offset;
	bool have_source_length;
	uint64_t source_length;
	bool have_source_sha256;
	uint8_t source_sha256[INSTALL_STREAM_SHA256_SIZE];
	bool verify_readback;
	const uint8_t *unique_guids;
	size_t unique_guid_count;
	const install_partition_authorization *authorization;
#ifdef INSTALL_WRITER_TEST_UNALLOCATED
	bool test_unallocated;
	uint64_t test_unallocated_start_sector;
	uint64_t test_unallocated_sector_count;
	bool dry_run;
	bool hash_only;
#endif
	install_writer_progress_fn progress;
	void *progress_opaque;
}install_writer_options;

typedef struct install_writer_result{
	install_writer_status status;
	install_writer_status rollback_status;
	bool rolled_back;
	uint64_t source_length;
	uint8_t source_sha256[INSTALL_STREAM_SHA256_SIZE];
	uint8_t target_sha256[INSTALL_STREAM_SHA256_SIZE];
#ifdef INSTALL_WRITER_TEST_UNALLOCATED
	char detail[128];
#endif
}install_writer_result;

/*
 * The source is staged and hashed before the first target write. The target
 * must be a kernel-reported partition and must pass the shared protected-
 * partition policy. The original range is backed up before writing; any
 * failure after that point restores and verifies it before returning.
 */
extern install_writer_status install_writer_run(
	const install_writer_options *options,install_writer_result *result);

extern const char *install_writer_status_name(install_writer_status status);

#ifdef INSTALL_WRITER_TEST_UNALLOCATED
/*
 * Validate that [byte_offset, byte_offset+byte_length) lies in one GPT free
 * range of the whole-disk fd and does not touch either GPT copy. Only built
 * with INSTALL_WRITER_TEST_UNALLOCATED; production images have no such path.
 */
extern int install_writer_test_validate_gpt(int fd,unsigned block,
	uint64_t byte_offset,uint64_t byte_length,
	char *message,size_t message_size);
#endif

#endif
