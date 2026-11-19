/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef PARTMGR_MANAGER_H
#define PARTMGR_MANAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <gpt.h>
#include <install/protected-partition.h>
#include "mbr.h"

struct partmgr_manager;

/* Opens a writable device and holds an exclusive advisory writer lock. The
 * optional block path must identify the same device as the descriptor. */
int partmgr_manager_open(const char *device, const char *block_path,
	struct partmgr_manager **out);
void partmgr_manager_close(struct partmgr_manager *manager);

/* Loading is strict by default. GPT_LOAD_DEGRADED reports the valid copy (or
 * both valid but divergent copies) through status without changing media. */
int partmgr_manager_load_gpt(struct partmgr_manager *manager, unsigned flags,
	unsigned *status);
int partmgr_manager_create_gpt(struct partmgr_manager *manager,
	const uint8_t disk_guid[16]);
int partmgr_manager_create_gpt_ex(struct partmgr_manager *manager,
	const uint8_t disk_guid[16],unsigned flags);
int partmgr_manager_load_mbr(struct partmgr_manager *manager,
	unsigned sector_size);

/* Returned tables are borrowed and remain staged until commit or rollback. */
gpt *partmgr_manager_gpt(struct partmgr_manager *manager);
struct partmgr_mbr *partmgr_manager_mbr(struct partmgr_manager *manager);
bool partmgr_manager_committed(const struct partmgr_manager *manager);

/* Commit reserves and rescans a live disk. Rollback discards staged edits
 * or restores the original table while a committed handle is still open. */
int partmgr_manager_repair(struct partmgr_manager *manager, unsigned source);
int partmgr_manager_commit(struct partmgr_manager *manager);
/* The installer supplies authorization from its verified manifest and active slot. */
int partmgr_manager_commit_authorized(struct partmgr_manager *manager,
	const install_partition_authorization *authorization);
int partmgr_manager_check(struct partmgr_manager *manager,
	const install_partition_authorization *authorization);
int partmgr_manager_rollback(struct partmgr_manager *manager);
int partmgr_manager_rescan(struct partmgr_manager *manager);

#endif
