/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "sched-starvation"
#include <defines.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <kernel/core/log.h>
#include <kernel/core/kernel.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>
#include <kernel/task/sync.h>
#include <kernel/soc/cpu.h>

struct starvation_state {
	wait_queue queues[2];
	bool started[2];
	bool stop;
	task *contenders[3];
	uint64_t baseline[3];
	uint64_t switches[3];
};

struct starvation_peer_arg {
	struct starvation_state *state;
	unsigned int index;
};

static int start_starvation_task(task *task_handle)
{
	int error;

	selftest_wait wait = selftest_wait_begin("task_start succeeds",__FILE__,__LINE__);
	for (;;) {
		error = task_start(task_handle);
		if (!error)
			return 0;
		if (error != EBUSY)
			return error;
		selftest_wait_check(&wait,true,"task pid=%d start result=%d",task_handle->pid,error);
		task_yield();
	}
}

static void starvation_peers_parked(struct starvation_state *state)
{
	selftest_wait wait = selftest_wait_begin("both starvation peers parked",__FILE__,__LINE__);
	for (;;) {
		bool parked;

		sched_lock_acquire();
		parked = !list_queue_empty(&state->queues[0].waiters) &&
			 !list_queue_empty(&state->queues[1].waiters);
		sched_lock_release();
		if (parked)
			return;
		selftest_wait_check(&wait,true,"peer0 started=%u peer1 started=%u parked=%u",
			state->started[0],state->started[1],parked);
		task_yield();
	}
}

static int starvation_peer(void *arg)
{
	struct starvation_peer_arg *peer = arg;

	atomic_store_explicit(&peer->state->started[peer->index], true,
			      memory_order_release);
	selftest_wait_while(!atomic_load_explicit(&peer->state->stop, memory_order_acquire)) {
		wait_queue *queue = &peer->state->queues[peer->index];
		wait_queue_entry entry;
		int error = wait_queue_prepare_many(&entry, &queue, 1,
						   selftest_wait_budget(), true);
		if (error)
			panic("selftest wait failed: starvation peer queue; last index=%u prepare=%d",
			      peer->index, error);
		if (atomic_load_explicit(&peer->state->stop, memory_order_acquire)) {
			wait_queue_cancel_prepared();
			break;
		}
		error = wait_queue_sleep_prepared();
		if (error)
			panic("selftest wait failed: starvation peer wake; last index=%u result=%d stop=%u",
			      peer->index, error, peer->state->stop);
		if (!atomic_load_explicit(&peer->state->stop, memory_order_acquire))
			wait_queue_wake_one(&peer->state->queues[peer->index ^ 1]);
	}
	return 0;
}

static int starvation_cpu(void *arg)
{
	struct starvation_state *state = arg;

	selftest_wait_while(!atomic_load_explicit(&state->stop, memory_order_acquire))
		task_yield();
	return 0;
}

static int starvation_watchdog(void *arg)
{
	struct starvation_state *state = arg;
	int woken;

	sched_lock_acquire();
	for (unsigned int i = 0; i < 3; i++)
		state->baseline[i] = state->contenders[i]->switches;
	sched_lock_release();
	woken = wait_queue_wake_one(&state->queues[0]);
	selftest_wait wait = selftest_wait_begin("256 contender scheduling decisions",__FILE__,__LINE__);
	while (woken == 1) {
		uint64_t total = 0;

		sched_lock_acquire();
		for (unsigned int i = 0; i < 3; i++) {
			state->switches[i] = state->contenders[i]->switches -
					     state->baseline[i];
			total += state->switches[i];
		}
		sched_lock_release();
		if (total >= 256)
			break;
		selftest_wait_check(&wait,true,"switches=%llu/%llu/%llu total=%llu",
			(unsigned long long)state->switches[0],(unsigned long long)state->switches[1],
			(unsigned long long)state->switches[2],(unsigned long long)total);
		task_msleep(1);
	}
	atomic_store_explicit(&state->stop, true, memory_order_release);
	wait_queue_wake_all(&state->queues[0]);
	wait_queue_wake_all(&state->queues[1]);
	return woken == 1 ? 0 : EIO;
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
		selftest_task_join(first, NULL);
	else if (first)
		task_free(first);
	if (second_started)
		selftest_task_join(second, NULL);
	else if (second)
		task_free(second);
	if (cpu_started)
		selftest_task_join(cpu, NULL);
	else if (cpu)
		task_free(cpu);
	if (watchdog_started)
		selftest_task_join(watchdog, NULL);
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
	uint64_t total;
	cpumask_t affinity;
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
		error = ENOMEM;
		goto fail;
	}
	state.contenders[0] = first;
	state.contenders[1] = second;
	state.contenders[2] = cpu;
	cpumask_zero(&affinity);
	cpumask_set(&affinity, cpu_get_current()->index);
	for (unsigned int i = 0; i < 3; i++) {
		error = sched_task_set_affinity(state.contenders[i], &affinity);
		if (error)
			goto fail;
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
	selftest_wait_while(!atomic_load_explicit(&state.started[0], memory_order_acquire) ||
	       !atomic_load_explicit(&state.started[1], memory_order_acquire))
		task_yield();
	starvation_peers_parked(&state);
	error = start_starvation_task(watchdog);
	if (error) {
		log_error("FAIL: cannot start starvation watchdog: %d", error);
		goto fail;
	}
	watchdog_started = true;
	task_join(watchdog, NULL);
	task_join(first, NULL);
	task_join(second, NULL);
	task_join(cpu, NULL);
	total = state.switches[0] + state.switches[1] + state.switches[2];
	log_debug("starvation test switches: cpu=%"FMT_U64" peers=%"FMT_U64"/%"FMT_U64,
		 state.switches[2], state.switches[0], state.switches[1]);
	if (total < 256 || !state.switches[0] || !state.switches[1] ||
	    state.switches[2] * 4 < total) {
		log_error("FAIL: CPU-bound peer did not get a fair share");
		return EIO;
	}
	log_debug("starvation test passed");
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
