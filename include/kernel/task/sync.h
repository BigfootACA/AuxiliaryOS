/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Sleepable synchronization primitives
 *
 */

#ifndef _KERNEL_SYNC_H
#define _KERNEL_SYNC_H
#include<kernel/task/task.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct mutex mutex;
typedef struct completion completion;

#if defined(HAVE_spinlock)&&defined(HAVE_wait_queue)
struct mutex{
	spinlock lock;
	wait_queue wait;
	bool held;
#ifdef CONFIG_DEBUG_MUTEX
	void*owner;
	bool owner_mismatch;
#endif
};
#define HAVE_mutex
#define mutex_initiator(_name) (mutex){.lock=spinlock_initiator,.wait=wait_queue_initiator(_name)}

struct completion{
	spinlock lock;
	wait_queue wait;
	unsigned done;
	bool all;
};
#define HAVE_completion
#define completion_initiator(_name) (completion){.lock=spinlock_initiator,.wait=wait_queue_initiator(_name)}

extern void mutex_init(mutex*m,const char*name);
extern int mutex_trylock(mutex*m);
extern int mutex_lock(mutex*m);
/* Interruptible lock acquisition with a bounded wait when timers run. */
extern int mutex_lock_timeout(mutex*m,uint64_t timeout_ms);
/* Zero keeps the existing unbounded acquisition for legacy callers. */
extern int mutex_lock_uninterruptible_timeout(mutex*m,uint64_t timeout_ms);
/* Explicit lock-free boundary; the caller must hold no other locks.
 * Freezing leaves mutex ownership unchanged until acquisition resumes. */
extern int mutex_lock_handoff(mutex*m);
extern int mutex_lock_uninterruptible(mutex*m);
extern void mutex_unlock(mutex*m);
extern bool mutex_is_locked(mutex*m);

extern void completion_init(completion*c,const char*name);
extern void completion_reinit(completion*c);
extern void complete(completion*c);
extern void complete_all(completion*c);
extern int wait_for_completion(completion*c);
extern int wait_for_completion_interruptible(completion*c);
extern int wait_for_completion_killable(completion*c);
extern int wait_for_completion_uninterruptible(completion*c);
/* Explicit lock-free worker boundary: callers must hold no other locks.
 * Freezing does not consume or fabricate a completion. */
extern int wait_for_completion_handoff(completion*c);
/* The same worker boundary, giving up with ETIMEDOUT after ms. */
extern int wait_for_completion_handoff_timeout(completion*c,uint64_t ms);
extern int wait_for_completion_timeout(completion*c,uint64_t ms);
/* Early-boot bounded wait using the architecture cycle counter. */
extern int wait_for_completion_cycle_timeout(completion*c,uint64_t ms);
#ifdef CONFIG_FULL_SELFTEST
extern void sync_test_set_wait_unavailable(bool unavailable);
#endif
/* Deaf to signals: only the completion or the deadline ends it. */
extern int wait_for_completion_uninterruptible_timeout(completion*c,uint64_t ms);
#endif

#ifdef __cplusplus
}
#endif
#endif
