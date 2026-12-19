/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_JOURNAL_H
#define AUXINSTALL_JOURNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <auxinstall/manifest.h>

#define AUXINSTALL_STATE_DIRECTORY "/var/lib/auxinstall"
#define AUXINSTALL_JOURNAL_PATH "/var/lib/auxinstall/transaction.auxj"
#define AUXINSTALL_JOURNAL_NEXT_PATH "/var/lib/auxinstall/transaction.auxj.new"
#define AUXINSTALL_WORKER_LOCK_PATH "/var/lib/auxinstall/worker.lock"
#define AUXINSTALL_JOURNAL_MAX (8U * 1024U * 1024U)
#define AUXINSTALL_FLOOR_PATH AUX_INSTALL_VERSION_FLOOR_PATH
#define AUXINSTALL_FLOOR_MAGIC AUX_INSTALL_VERSION_FLOOR_MAGIC
#define AUXINSTALL_FLOOR_SIZE AUX_INSTALL_VERSION_FLOOR_SIZE
#define AUXINSTALL_FLOOR_INIT_NAME "version-floor.initialized"
#define AUXINSTALL_FLOOR_INIT_MAGIC "AUXINIT1"
#define AUXINSTALL_FLOOR_INIT_PATH \
	"/auxos_meta/auxinstall/" AUXINSTALL_FLOOR_INIT_NAME

enum auxinstall_journal_type {
	AUXINSTALL_JOURNAL_BINDING = 1,
	AUXINSTALL_JOURNAL_INTENT,
	AUXINSTALL_JOURNAL_COMPLETE,
	AUXINSTALL_JOURNAL_READBACK,
	AUXINSTALL_JOURNAL_STATE,
	AUXINSTALL_JOURNAL_RETIRED_RESULT,
	AUXINSTALL_JOURNAL_VERIFY_INTENT,
	AUXINSTALL_JOURNAL_EVENT,
};

enum auxinstall_transaction_state {
	AUXINSTALL_TX_NEW,
	AUXINSTALL_TX_RUNNING,
	AUXINSTALL_TX_INTERRUPTED,
	AUXINSTALL_TX_ABORTED,
	AUXINSTALL_TX_COMPLETED,
	AUXINSTALL_TX_FAILED,
};

struct auxinstall_journal {
	int fd;
	uint64_t sequence;
	uint64_t event_sequence;
	uint64_t manifest_version;
	char install_id[37];
	char manifest_sha256[65];
	char active_slot;
	char target_slot;
	char device_id[65];
	enum auxinstall_transaction_state state;
	int result;
	unsigned item_state[128];
	unsigned item_action[128];
	bool item_intent[128];
	bool item_complete[128];
	bool item_readback[128];
};

int auxinstall_journal_open(struct auxinstall_journal *journal);
int auxinstall_journal_view(struct auxinstall_journal *journal);
bool auxinstall_journal_over(const struct auxinstall_journal *journal);
int auxinstall_journal_restart(struct auxinstall_journal *journal);
void auxinstall_journal_close(struct auxinstall_journal *journal);
int auxinstall_journal_lock(int *fd);
int auxinstall_journal_holder(pid_t *pid);
int auxinstall_journal_stop_holder(int timeout);
int auxinstall_journal_binding(struct auxinstall_journal *journal,
	const char *install_id, uint64_t manifest_version, const char *manifest_sha256,
	char active_slot,
	char target_slot, const char *device_id);
int auxinstall_journal_append(struct auxinstall_journal *journal,
	uint16_t type, const char *payload, size_t length);
int auxinstall_journal_item(struct auxinstall_journal *journal, uint16_t type,
	unsigned item, unsigned action);
int auxinstall_journal_state(struct auxinstall_journal *journal,
	enum auxinstall_transaction_state state);
int auxinstall_journal_finish(struct auxinstall_journal *journal,
	enum auxinstall_transaction_state state, int result);
int auxinstall_journal_recover(struct auxinstall_journal *journal);
const char *auxinstall_state_name(enum auxinstall_transaction_state state);
int auxinstall_floor_read(uint64_t *value);
int auxinstall_floor_provision(void);
int auxinstall_floor_write(uint64_t value);
int auxinstall_floor_recover(const struct auxinstall_journal *journal);

#endif
