/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef VMMGRD_BUS_H
#define VMMGRD_BUS_H

#include "vmmgrd.h"
#include "runtime.h"
#include <ipcbus.h>

struct vmmgr_server;
struct vmmgr_binding;

struct vmmgr_control {
	struct vmmgr_binding *binding;
	const char *method;
};

/* Bounded history retains only Status/Destroy and Status/Cancel handles. */
#define VMMGR_HISTORY 128
/* Keep one uid from consuming every retained history slot. */
#define VMMGR_HISTORY_PER_UID 32
/* Bound repeated unknown owner results for a deferred Create. */
#define VMMGR_CREATE_RESUME_LIMIT 8
#define VMMGR_CREATE_RESUME_TIMEOUT_NS UINT64_C(1000000000)
/* Keep room for one Create's object publication, worker setup and rollback. */
#define VMMGR_CREATE_FD_RESERVE 32
/* Leave room for one terminal operation and group-drain bus/subscription. */
#define VMMGR_CONTROL_FD_RESERVE 4
struct vmmgr_operation {
	struct vmmgr_server *server;
	uid_t uid;
	uint64_t connection, id, instance, completed_ns;
	void *arguments;
	size_t arguments_size;
	char request[65], method[16], vm[192];
	int status, cancel, error, image;
	uint64_t lease, resume_deadline_ns;
	unsigned int resumes;
	ipcbus_call *waiting;
	bool done;
};

struct vmmgr_binding {
	struct vmmgr_server *server;
	uint64_t instance;
	int handles[16];
	unsigned int count;
	int status, operation, destroy;
	int events;
	uint64_t event_sequence;
	struct vmmgr_control controls[5];
	uid_t uid;
	bool destroyed, compacted;
	uint64_t expires_ns;
};

struct vmmgr_server {
	struct vmmgr manager;
	int bus;
	char path[128];
	struct vmmgr_binding bindings[VMMGR_HISTORY];
	struct vmmgr_worker workers[VMMGR_MAX_VMS];
	vm_platform platform;
	uint64_t next_lease;
	bool runtime;
	char group[128];
	int info;
	uint64_t next_operation;
	struct vmmgr_operation operations[VMMGR_HISTORY];
#ifdef CONFIG_SELFTEST
	bool test_force_owner_live;
	bool test_fd_headroom_fail;
	bool test_run_oom_once;
	bool test_guest_exit_once;
	bool test_guest_exit_gate;
	bool test_pidfd_fail_once;
	int test_guest_exit_notify, test_guest_exit_proceed;
	int test_guest_exit_callback_notify, test_guest_exit_callback_proceed;
	int test_guest_exit_reaped_notify;
	int test_pidfd_notify, test_pidfd_proceed;
#endif
};

int vmmgr_server_open(struct vmmgr_server *server, const char *path,
		      const struct vmmgr_hooks *hooks);
int vmmgr_server_close(struct vmmgr_server *server);
int vmmgr_transition(struct vmmgr_server *server, uid_t uid, uint64_t epoch,
		     uint64_t instance, bool start, uint64_t revision,
		     unsigned int timeout);
int vmmgr_parse_create(struct vmmgr_server *server, const ipcbus_message *msg,
		       struct vmmgr_request *request);
int vmmgr_publish_ready(struct vmmgr_server *server);
int vmmgr_private_acl(int handle, uid_t uid, unsigned int access);
int vmmgr_operation_begin(struct vmmgr_server *server,
			  const ipcbus_message *msg, const char *method,
			  uint64_t instance, const void *arguments, size_t size,
			  struct vmmgr_operation **operation);
void vmmgr_operation_finish(struct vmmgr_operation *operation,
			    uint64_t instance, int error);
int vmmgr_operation_reply(struct vmmgr_operation *operation, ipcbus_call *call,
			  bool create);
int vmmgr_operation_find(struct vmmgr_server *server, const ipcbus_message *msg,
			 ipcbus_call *call);
void vmmgr_operations_close(struct vmmgr_server *server);
uint64_t vmmgr_now_ns(void);
void vmmgr_operations_prune(struct vmmgr_server *server);
int vmmgr_poll_timeout(struct vmmgr_server *server);
void vmmgr_bindings_prune(struct vmmgr_server *server);
void vmmgr_creates_resume(struct vmmgr_server *server);
void vmmgr_emit_event(struct vmmgr_server *server, uint64_t instance,
		      const char *kind, const char *operation,
		      uint64_t revision);

#endif
