/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_HANDOFF_TEST_PRIVATE_H
#define KERNEL_TESTS_HANDOFF_TEST_PRIVATE_H

#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include<kernel/task/signal.h>
#include<kernel/mm/pinned.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/inventory.h>
#include<kernel/soc/cpu.h>
#include<kernel/time/timer.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/cmdline.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<string.h>
#include<platform.h>
#include"user-probe.h"

typedef struct handoff_worker{
	task*thread;
	uint32_t stop;
	uint32_t counter;
	bool cooperate;
	bool started;
}handoff_worker;

typedef struct handoff_user{
	task*thread;
	mm_pinned_region*memory;
	bool started;
}handoff_user;

extern bool handoff_check(bool success,const char*description);
extern bool handoff_worker_start(handoff_worker*worker,bool cooperate,int cpu_index);
extern void handoff_worker_stop(handoff_worker*worker);
extern bool handoff_user_start(handoff_user*user);
extern bool handoff_user_start_probe(handoff_user*user,const uint8_t*probe,size_t code_size);
extern void handoff_user_stop(handoff_user*user);
extern uint32_t handoff_user_count(handoff_user*user);
extern bool handoff_wait_counter(const uint32_t*counter,uint32_t previous,uint64_t milliseconds);
extern void handoff_migration_timeout_test(void);
extern void handoff_stopped_test(void);
extern void handoff_mutex_test(void);
extern void handoff_unix_test(void);
extern void handoff_park_test(void);

#endif
