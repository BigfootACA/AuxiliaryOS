/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef VMMGRD_H
#define VMMGRD_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#define VMMGR_PATH "/system/vmmgrd"
#define VMMGR_MAX_VMS 8
#define VMMGR_MAX_CLIENTS 16
#define VMMGR_MIB UINT64_C(1048576)
#define VMMGR_VM_MEMORY (320 * VMMGR_MIB)
#define VMMGR_UID_MEMORY (640 * VMMGR_MIB)
#define VMMGR_POOL_MEMORY (2048 * VMMGR_MIB)

enum vmmgr_state {
	VMMGR_EMPTY,
	VMMGR_CREATING,
	VMMGR_STOPPED,
	VMMGR_RUNNING,
	VMMGR_FAILED,
	VMMGR_DESTROYING,
	VMMGR_QUARANTINED,
};

struct vmmgr_caller {
	uid_t uid;
	/* Internal lease and authenticated connection cookies, never payload PIDs. */
	uint64_t process, connection;
	bool initial_userns;
};

struct vmmgr_request {
	char name[64];
	uint64_t ram, memory, quota_us;
	unsigned int cpus, pids;
	int image_fd;
	unsigned int serial;
	bool console;
	char cmdline[4096];
};

struct vmmgr_vm {
	uint64_t instance, revision;
	uint64_t last_event_ns;
	struct vmmgr_caller creator;
	struct vmmgr_request config;
	enum vmmgr_state state;
	bool busy, retired, prepared, publishing, announced;
	int last_error;
	char last_error_stage[16];
	char last_exit_kind[24], last_exit_reason[64];
};

struct vmmgr_totals {
	uint64_t memory;
	unsigned int vms, cpus;
};

struct vmmgr_hooks {
	bool contained;
	/* Zero is alive, ESRCH is dead, EAGAIN is unknown. */
	int (*peer_live)(void *data, const struct vmmgr_caller *caller);
	int (*prepare)(void *data, const struct vmmgr_vm *vm);
	int (*release)(void *data, const struct vmmgr_vm *vm);
	int (*publish)(void *data, const struct vmmgr_vm *vm);
	int (*update)(void *data, const struct vmmgr_vm *vm);
	void (*event)(void *data, const struct vmmgr_vm *vm,
		      const char *kind, const char *operation);
	void (*unpublish)(void *data, const struct vmmgr_vm *vm);
	void *data;
	void *objects;
};

struct vmmgr {
	pthread_mutex_t lock;
	uint64_t epoch, next_instance;
	uid_t allowed[VMMGR_MAX_CLIENTS];
	uint64_t collection_revision[VMMGR_MAX_CLIENTS];
	unsigned int allowed_count;
	struct vmmgr_vm vms[VMMGR_MAX_VMS];
	struct vmmgr_hooks hooks;
};

/* Internal helpers return zero or a positive errno; bus replies negate it. */
int vmmgr_init(struct vmmgr *mgr, uint64_t epoch,
	       const struct vmmgr_hooks *hooks);
int vmmgr_fini(struct vmmgr *mgr);
bool vmmgr_allowed(struct vmmgr *mgr, uid_t uid);
int vmmgr_create(struct vmmgr *mgr, const struct vmmgr_caller *caller,
		 const struct vmmgr_request *request, uint64_t *instance);
int vmmgr_get(struct vmmgr *mgr, uid_t uid, uint64_t epoch,
	      uint64_t instance, struct vmmgr_vm *copy);
int vmmgr_recheck(struct vmmgr *mgr, uid_t uid, uint64_t epoch, uint64_t instance);
int vmmgr_destroy(struct vmmgr *mgr, uid_t uid, uint64_t epoch,
		  uint64_t instance);
int vmmgr_revoke(struct vmmgr *mgr, uint64_t process, uint64_t connection);
void vmmgr_totals(struct vmmgr *mgr, const uid_t *uid,
		  struct vmmgr_totals *totals);
void vmmgr_list(struct vmmgr *mgr, uid_t uid, uint64_t *instances,
		 unsigned int *count, uint64_t *revision);
const char *vmmgr_state_name(enum vmmgr_state state);
int vmmgr_containment_check(void);

#endif
