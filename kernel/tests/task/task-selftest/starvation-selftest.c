/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "sched-starvation"
#include <defines.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>

struct starvation_state {
	wait_queue queues[2];
	atomic_bool started[2];
	atomic_bool stop;
};

struct starvation_peer_arg {
	struct starvation_state *state;
	unsigned int index;
};

static int start_starvation_task(task *task_handle)
{
	int error;

	for (unsigned int attempt = 0; attempt < 100; attempt++) {
		error = task_start(task_handle);
		if (!error)
			return 0;
		if (error != EBUSY)
			return error;
		task_yield();
	}
	return error;
}

static bool starvation_peers_parked(
	struct starvation_state *state, uint64_t timeout_ms
)
{
	uint64_t deadline = timer_read_milliseconds() + timeout_ms;

	for (;;) {
		bool parked;

		sched_lock_acquire();
		parked = !list_queue_empty(&state->queues[0].waiters) &&
			 !list_queue_empty(&state->queues[1].waiters);
		sched_lock_release();
		if (parked)
			return true;
		if (timer_read_milliseconds() >= deadline)
			return false;
		task_yield();
	}
}

static int starvation_peer(void *arg)
{
	struct starvation_peer_arg *peer = arg;

	atomic_store_explicit(&peer->state->started[peer->index], true,
			      memory_order_release);
	while (!atomic_load_explicit(&peer->state->stop, memory_order_acquire)) {
		wait_queue_wait(&peer->state->queues[peer->index]);
		if (!atomic_load_explicit(&peer->state->stop, memory_order_acquire))
			wait_queue_wake_one(&peer->state->queues[peer->index ^ 1]);
	}
	return 0;
}

static int starvation_cpu(void *arg)
{
	struct starvation_state *state = arg;

	while (!atomic_load_explicit(&state->stop, memory_order_acquire))
		task_yield();
	return 0;
}

static int starvation_watchdog(void *arg)
{
	struct starvation_state *state = arg;

	task_msleep(300);
	atomic_store_explicit(&state->stop, true, memory_order_release);
	wait_queue_wake_all(&state->queues[0]);
	wait_queue_wake_all(&state->queues[1]);
	return 0;
}

static void starvation_stop_workers(
	struct starvation_state *state, task *first, bool first_started,
	task *second, bool second_started, task *cpu, bool cpu_started,
	task *watchdog, bool watchdog_started
)
{
	atomic_store_explicit(&state->stop, true, memory_order_release);
	if (watchdog_started)
		task_wake(watchdog);
	wait_queue_wake_all(&state->queues[0]);
	wait_queue_wake_all(&state->queues[1]);
	if (first_started)
		task_join(first, NULL);
	else if (first)
		task_free(first);
	if (second_started)
		task_join(second, NULL);
	else if (second)
		task_free(second);
	if (cpu_started)
		task_join(cpu, NULL);
	else if (cpu)
		task_free(cpu);
	if (watchdog_started)
		task_join(watchdog, NULL);
	else if (watchdog)
		task_free(watchdog);
}

static int starvation_self_test(void)
{
	struct starvation_state state = {
		.queues = {
			wait_queue_initiator("sched-starvation-a"),
			wait_queue_initiator("sched-starvation-b")
		}
	};
	struct starvation_peer_arg peers[2] = {
		{ .state = &state, .index = 0 },
		{ .state = &state, .index = 1 }
	};
	uint64_t started = timer_read_milliseconds();
	uint64_t elapsed, cpu_runtime;
	bool first_started = false, second_started = false;
	bool cpu_started = false, watchdog_started = false;
	int error;
	task *first = task_create_kernel_ex(
		"starvation-peer", starvation_peer, &peers[0],
		TASK_PRIORITY_DEFAULT, false
	);
	task *second = task_create_kernel_ex(
		"starvation-peer", starvation_peer, &peers[1],
		TASK_PRIORITY_DEFAULT, false
	);
	task *cpu = task_create_kernel_ex(
		"starvation-cpu", starvation_cpu, &state,
		TASK_PRIORITY_DEFAULT, false
	);
	task *watchdog = task_create_kernel_ex(
		"starvation-watchdog", starvation_watchdog, &state, 0, false
	);

	if (!first || !second || !cpu || !watchdog) {
		log_error("FAIL: cannot create starvation workers");
		return EIO;
	}
	error = start_starvation_task(cpu);
	if (error) {
		log_error("FAIL: cannot start starvation cpu worker: %d", error);
		goto fail;
	}
	cpu_started = true;
	error = start_starvation_task(first);
	if (error) {
		log_error("FAIL: cannot start first starvation peer: %d", error);
		goto fail;
	}
	first_started = true;
	error = start_starvation_task(second);
	if (error) {
		log_error("FAIL: cannot start second starvation peer: %d", error);
		goto fail;
	}
	second_started = true;
	error = start_starvation_task(watchdog);
	if (error) {
		log_error("FAIL: cannot start starvation watchdog: %d", error);
		goto fail;
	}
	watchdog_started = true;
	while (!atomic_load_explicit(&state.started[0], memory_order_acquire) ||
	       !atomic_load_explicit(&state.started[1], memory_order_acquire))
		task_yield();
	if (!starvation_peers_parked(&state, 1000)) {
		log_error("FAIL: starvation peers did not park");
		error = EIO;
		goto fail;
	}
	if (wait_queue_wake_one(&state.queues[0]) != 1) {
		log_error("FAIL: cannot start starvation workers");
		error = EIO;
		goto fail;
	}
	task_join(watchdog, NULL);
	elapsed = timer_read_milliseconds() - started;
	cpu_runtime = task_runtime_milliseconds(cpu);
	task_join(first, NULL);
	task_join(second, NULL);
	task_join(cpu, NULL);
	log_info(
		"starvation test elapsed=%"FMT_U64"ms cpu_runtime=%"FMT_U64"ms",
		elapsed, cpu_runtime
	);
	if (elapsed < 300 || cpu_runtime * 4 < elapsed) {
		log_error("FAIL: CPU-bound peer did not get a fair share");
		return EIO;
	}
	log_info("starvation test passed");
	return 0;

fail:
	starvation_stop_workers(
		&state, first, first_started, second, second_started,
		cpu, cpu_started, watchdog, watchdog_started
	);
	return error ? error : EIO;
}

REGISTER_SELFTEST(
	scheduler_starvation, "scheduler-starvation", "sched_selftest",
	"scheduler starvation self test", starvation_self_test,
	SELFTEST_DEFAULT
);
