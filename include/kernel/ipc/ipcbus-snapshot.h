/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_IPC_IPCBUS_SNAPSHOT_H
#define _KERNEL_IPC_IPCBUS_SNAPSHOT_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/ipc/ipcbus.h>

/*
 * Reply to a Snapshot method with one checked ipcbus value in a read-only,
 * sealed shared mapping. value still occupies the caller's stack or heap
 * when this returns; only the reply names the snapshot.
 */
extern int ipcbus_snapshot_reply(ipcbus_kcall*call,const void*value,size_t len,
	uint32_t schema_version,uint64_t instance,uint64_t generation,
	const char*encoding);

/* Common Snapshot request: property must name the advertised summary. */
extern int ipcbus_snapshot_request(ipcbus_kcall*call,const char**property,
	uint64_t*generation);
#endif
