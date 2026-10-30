/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_NS_IPC_H
#define _KERNEL_NS_IPC_H
#include<defines.h>
#include<stdint.h>
#include<kernel/core/spinlock.h>
#include<kernel/ns/namespace.h>
#ifdef __cplusplus
extern "C"{
#endif
#define IPC_SHM_SEGMENTS_MAX 1024U
struct shm_segment;
typedef struct ipc_shm_state{
	spinlock lock;
	struct shm_segment*table[IPC_SHM_SEGMENTS_MAX];
	uint16_t sequence[IPC_SHM_SEGMENTS_MAX];
}ipc_shm_state;

typedef struct ipc_namespace{
	ns_common ns;
	ipc_shm_state shm;
}ipc_namespace;

/* Referenced namespace of the caller; drop with ns_put(). */
extern ipc_namespace*ipc_current(void);
/* kernel/mm/shmem/sysv.c: drop every segment a dying namespace still owns. */
extern void ipc_shm_release(ipc_namespace*ns);
#ifdef __cplusplus
}
#endif
#endif
