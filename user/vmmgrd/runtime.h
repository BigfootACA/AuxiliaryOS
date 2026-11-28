/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef VMMGRD_RUNTIME_H
#define VMMGRD_RUNTIME_H

#include "vmmgrd.h"
#include "../vm-host/vm-host.h"
#include <ipcbus.h>

struct vmmgr_server;

struct vmmgr_worker {
	struct vmmgr_server *server;
	uint64_t instance, lease, connection, worker_bus;
	uid_t uid;
	pid_t pid;
	int gate, link, pidfd;
	bool dead, stopped, guest_exit, guest_oom;
	char path[192], lifetime_path[192], member[64], group[128];
};

struct vmmgr_native_cpu {
	ipcbus_shm_ref mapping;
	void *page;
	int submit, complete;
};

struct vmmgr_native {
	int bus, owner, stream, stage;
	void *stage_addr;
	char path[128];
	uint64_t epoch;
	struct vmmgr_native_cpu cpus[2];
	unsigned int count;
};

int vmmgr_rpc(int bus, const char *path, const char *method, ipcbus_value *args,
	      ipcbus_result *result);
ipcbus_value *vmmgr_args(void);
void vmmgr_int(ipcbus_value *map, const char *key, uint64_t value);
void vmmgr_string(ipcbus_value *map, const char *key, const char *value);
int vmmgr_platform_read(int bus, vm_platform *platform);
int vmmgr_native_start(struct vmmgr_native *native,
		       const struct vmmgr_request *request,
		       const vm_platform *platform, const void *image,
		       size_t image_size, const void *dtb, size_t dtb_size,
		       uint64_t entry_offset, bool inject_oom);
int vmmgr_native_stop(struct vmmgr_native *native, unsigned int timeout);
int vmmgr_runtime_open(struct vmmgr_server *server);
int vmmgr_runtime_lease(struct vmmgr_server *server, const ipcbus_message *msg,
			struct vmmgr_caller *caller,
			struct vmmgr_worker **worker);
int vmmgr_worker_call(struct vmmgr_server *server, uint64_t instance,
		      const char *method, unsigned int timeout, int *stream);
void vmmgr_lease_release(struct vmmgr_server *server, uint64_t lease);
void vmmgr_runtime_sweep(struct vmmgr_server *server);
int vmmgr_runtime_close(struct vmmgr_server *server);
int vmmgr_group_create(int bus, const char *parent, const char *name,
		       char *path, size_t capacity);
int vmmgr_group_action(int bus, const char *group, const char *method);
int vmmgr_group_drain(const char *group, unsigned int timeout);

#endif
