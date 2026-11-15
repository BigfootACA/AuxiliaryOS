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

#define VMMGR_HISTORY 128
struct vmmgr_operation {
	struct vmmgr_server *server;
	uid_t uid;
	uint64_t connection, id, instance, completed_ns;
	void *arguments;
	size_t arguments_size;
	char request[65], method[16], vm[192];
	int status, cancel, error, image;
	uint64_t lease;
	ipcbus_call *waiting;
	bool done;
};

struct vmmgr_binding {
	struct vmmgr_server *server;
	uint64_t instance;
	int handles[16];
	unsigned int count;
	int status;
	int operation;
	struct vmmgr_control controls[5];
	uid_t uid;
	bool destroyed;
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

#endif
