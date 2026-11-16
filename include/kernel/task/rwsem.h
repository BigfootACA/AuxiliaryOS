/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TASK_RWSEM_H
#define _KERNEL_TASK_RWSEM_H

#include<kernel/task/task.h>

#ifdef __cplusplus
extern "C"{
#endif

struct rw_semaphore{
	spinlock lock;
	list_queue waiters;
	unsigned readers;
	bool writer;
};

#define rwsem_initiator ((struct rw_semaphore){.lock=spinlock_initiator,\
	.waiters=list_queue_initiator})

extern void init_rwsem(struct rw_semaphore*sem);
/* Native lock convention: zero on success, positive errno on failure. */
extern int down_read(struct rw_semaphore*sem);
extern int down_write(struct rw_semaphore*sem);
extern int down_read_trylock(struct rw_semaphore*sem);
extern int down_write_trylock(struct rw_semaphore*sem);
extern void up_read(struct rw_semaphore*sem);
extern void up_write(struct rw_semaphore*sem);
extern void downgrade_write(struct rw_semaphore*sem);

#ifdef __cplusplus
}
#endif
#endif
