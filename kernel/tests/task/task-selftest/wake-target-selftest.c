/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>
#include <kernel/task/task.h>
#include <kernel/time/clockevent.h>
#include "../../../task/sched/sched-private.h"

#undef TAG
#define TAG "sched-wake-target"

static_assert(
	TASK_SLICE_MS == 100U,
	"the default wake window is the 100 ms slice, not ten ticks"
);
static_assert(
	TASK_SLICE_DEFAULT * (1000U / SCHED_TICK_HZ) == TASK_SLICE_MS,
	"the slice converts from ticks with the scheduler tick rate"
);

static int wake_target_entry(void *arg)
{
	(void)arg;
	return 0;
}

static int wake_target_self_test(void)
{
	task *first, *second, *current = task_current();
	cpu *c = cpu_get_current();
	sched_cpu *sc;
	bool linked_ready, defer_switching, defer_ready;
	bool order_target, tick_ok;
	int failed = 0;

	first = task_create_kernel_ex(
		"wake-target-first", wake_target_entry, NULL,
		TASK_PRIORITY_DEFAULT, false
	);
	second = task_create_kernel_ex(
		"wake-target-second", wake_target_entry, NULL,
		TASK_PRIORITY_DEFAULT, false
	);
	if (!first || !second) {
		log_error("FAIL: cannot create wake target fixtures");
		if (first)
			task_free(first);
		if (second)
			task_free(second);
		return ENOMEM;
	}
	if (!current || !(sc = sched_cpu_get(c))) {
		log_error("FAIL: no current scheduler state");
		task_free(first);
		task_free(second);
		return EIO;
	}

	sched_lock_acquire();
	sched_enqueue_locked(first);
	sched_enqueue_locked(second);
	/* An already-ready task must not be dropped by a later wake. */
	linked_ready = sched_wake_link_locked(second);
	/* A wake issued from sched_post_switch() must leave the slice alone. */
	sc->switching = true;
	defer_switching = !sched_wake_defer_locked(sc);
	sc->switching = false;
	defer_ready = sched_wake_defer_locked(sc);
	/* The woken task is chosen before FIFO peers at the same priority. */
	sc->wake_target = second;
	second->wake_target_cpu = sc;
	order_target = sched_wake_target_locked(
		sc, TASK_PRIORITY_DEFAULT, c
	) == second;
	sched_unlink_ready_locked(second);
	sc->wake_target = NULL;
	/* The runtime tick programs ten ticks to the 100 ms slice. */
	clockevent_device *event = clockevent_get_current();
	uint64_t tick_us = event && event->frequency ?
		event->tick_cycles * 1000000ULL / event->frequency : 0;
	tick_ok = tick_us >= 9900 && tick_us <= 10100 &&
		tick_us * TASK_SLICE_DEFAULT == TASK_SLICE_MS * 1000ULL;
	sched_unlink_ready_locked(first);
	second->state = TASK_NEW;
	first->state = TASK_NEW;
	sched_lock_release();

	if (!linked_ready) {
		log_error("FAIL: an already-ready wake stopped at the queue link");
		failed = 1;
	}
	if (!defer_switching || !defer_ready) {
		log_error("FAIL: a post-switch wake consumed the incoming slice");
		failed = 1;
	}
	if (!order_target) {
		log_error("FAIL: a queued same-priority task ran before the wake target");
		failed = 1;
	}
	if (!tick_ok) {
		log_error("FAIL: the default slice and the timer tick differ from 100 ms");
		failed = 1;
	}
	task_free(first);
	task_free(second);
	if (failed)
		return EIO;
	log_debug(
		"wake target test passed: window=%u ms, ticks=%u, tick=%"FMT_U64" us",
		TASK_SLICE_MS, TASK_SLICE_DEFAULT, tick_us
	);
	return 0;
}

REGISTER_SELFTEST(
	scheduler_wake_target, "scheduler-wake-target", "sched_selftest",
	"scheduler wake target self test", wake_target_self_test,
	SELFTEST_DEFAULT
);
