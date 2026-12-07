/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_SLOT_BACKEND_H
#define AUXINSTALL_SLOT_BACKEND_H

#include <auxinstall/slot.h>
#include <stdint.h>

struct gpt;

struct aux_slot_backend {
	int fd;
	int journal_fd;
	int bus;
	uint64_t block_instance;
	unsigned sector_size;
	char block_name[64];
	char block_path[128];
	struct gpt *table;
	size_t entry_index[AUX_SLOT_COUNT];
};

/* fd remains owned by the caller and must be serialized for this backend. */
int aux_slot_backend_init(struct aux_slot_backend *backend, int fd, int bus,
	uint64_t block_instance, int journal_fd, const char *block_name);
void aux_slot_backend_close(struct aux_slot_backend *backend);
int aux_slot_backend_read_journal(struct aux_slot_backend *backend,
	struct aux_slot_journal_record *record);
struct aux_slot_transaction_ops aux_slot_backend_operations(
	struct aux_slot_backend *backend);

#endif
