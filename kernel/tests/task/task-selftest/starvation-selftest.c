/* SPDX-License-Identifier: LGPL-3.0-or-later */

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
#include "../../../task/sched/sched-private.h"

#undef TAG
#define TAG "sched-starvation"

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

struct pick_case {
	const char *name;
	bool bound;
	/* Pretend another node has cpus, and queue the waiting task there. */
	bool remote_nodes;
	/* A wake target takes every pick that is due for remote work. */
	bool woken;
};

static int pick_entry(void *arg)
{
	(void)arg;
	return 0;
}

/*
 * Pick again and again with the run queue locked, queueing each picked task
 * once more as if it had yielded, until the waiting task gets its turn. The
 * real tasks of that priority are set aside meanwhile: being picked and queued
 * again would cost them their place, their node and any wake target link.
 */
static bool pick_reaches(const struct pick_case *test, task *busy, task *waiting)
{
	list_queue *ready = &sched_ready[TASK_PRIORITY_HIGHEST];
	list_queue others;
	bool reached = false, remote_nodes;
	uint64_t picks, remote_due;
	task *wake_target;
	sched_cpu *sc;
	cpu *c;

	sched_lock_acquire();
	c = cpu_get_current();
	sc = sched_cpu_get(c);
	picks = sc->picks;
	remote_due = sc->remote_due;
	if ((wake_target = sc->wake_target))
		wake_target->wake_target_cpu = NULL;
	sc->picks = 0;
	sc->remote_due = 0;
	sc->wake_target = NULL;
	others = *ready;
	*ready = (list_queue)list_queue_initiator;
	remote_nodes = __atomic_load_n(&sched_remote_nodes, __ATOMIC_RELAXED);
	__atomic_store_n(&sched_remote_nodes, test->remote_nodes, __ATOMIC_RELEASE);
	if (test->bound)
		sched_set_cpu_binding_locked(waiting, c);
	sched_enqueue_locked(busy);
	sched_enqueue_locked(waiting);
	if (!test->bound)
		waiting->node_nid = c->numa_nid + 1;
	for (unsigned int i = 0; i < 64 && !reached; i++) {
		task *picked;

		if (test->woken && !((sc->picks + 1) & 7U)) {
			sc->wake_target = busy;
			busy->wake_target_cpu = sc;
		}
		picked = sched_pick_locked();
		if (!picked)
			break;
		reached = picked == waiting;
		sched_enqueue_locked(picked);
	}
	sched_unlink_ready_locked(busy);
	sched_unlink_ready_locked(waiting);
	busy->state = TASK_NEW;
	waiting->state = TASK_NEW;
	__atomic_store_n(&sched_remote_nodes, remote_nodes, __ATOMIC_RELEASE);
	*ready = others;
	if (!list_queue_empty(ready))
		sched_ready_map |= BIT(TASK_PRIORITY_HIGHEST);
	sc->picks = picks;
	sc->remote_due = remote_due;
	if (wake_target && wake_target->state == TASK_READY &&
	    wake_target->queue_kind == TASK_QUEUE_READY) {
		sc->wake_target = wake_target;
		wake_target->wake_target_cpu = sc;
	}
	sched_lock_release();
	return reached;
}

static int starvation_pick_self_test(void)
{
	static const struct pick_case cases[] = {
		{ .name = "a bound task", .bound = true },
		{ .name = "a bound task among nodes", .bound = true, .remote_nodes = true },
		{ .name = "a task left on a node without cpus" },
		{ .name = "a remote task", .remote_nodes = true },
		{ .name = "a remote task behind wakes", .remote_nodes = true, .woken = true },
	};
	int error = 0;

	for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
		task *busy = task_create_kernel_ex(
			"starvation-busy", pick_entry, NULL, TASK_PRIORITY_HIGHEST, false
		);
		task *waiting = task_create_kernel_ex(
			"starvation-waiting", pick_entry, NULL, TASK_PRIORITY_HIGHEST, false
		);

		if (!busy || !waiting) {
			log_error("FAIL: cannot create pick fixtures");
			error = ENOMEM;
		} else if (!pick_reaches(&cases[i], busy, waiting)) {
			log_error("FAIL: %s starved behind local work", cases[i].name);
			error = EIO;
		}
		if (busy)
			task_free(busy);
		if (waiting)
			task_free(waiting);
	}
	return error;
}

REGISTER_SELFTEST(
	scheduler_starvation_pick, "scheduler-starvation-pick", "sched_selftest",
	"scheduler bound and remote pick self test", starvation_pick_self_test,
	SELFTEST_DEFAULT
);
