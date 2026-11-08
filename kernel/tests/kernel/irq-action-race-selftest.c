// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "irq-action-lifetime-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include "../../kernel/irq/irq-private.h"

#define IRQ_ACTION_LIFETIME_TIMEOUT_MS 10000U

struct irq_action_lifetime_state {
	struct irq_desc desc;
	struct irq_action action, remaining;
	bool handler_entered, release_handler, unlinked, reader_done;
	bool reaper_done, reclaimed, callback_valid, remaining_called, stop;
	int reaper_error;
};

struct irq_action_lifetime_worker {
	struct irq_action_lifetime_state *state;
	bool reaper;
};

static bool irq_action_lifetime_handler(unsigned int irq, void *arg)
{
	struct irq_action_lifetime_state *state = arg;
	struct irq_action *action = &state->action;
	bool valid;

	(void)irq;
	valid = __atomic_load_n(&action->fn, __ATOMIC_ACQUIRE) ==
		irq_action_lifetime_handler && action->arg == state &&
		__atomic_load_n(&action->next, __ATOMIC_ACQUIRE) == &state->remaining;
	__atomic_store_n(&state->callback_valid, valid, __ATOMIC_RELEASE);
	__atomic_store_n(&state->handler_entered, true, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&state->release_handler, __ATOMIC_ACQUIRE))
		task_yield();
	valid = __atomic_load_n(&action->fn, __ATOMIC_ACQUIRE) ==
		irq_action_lifetime_handler && action->arg == state &&
		__atomic_load_n(&action->next, __ATOMIC_ACQUIRE) == &state->remaining;
	if (!valid)
		__atomic_store_n(&state->callback_valid, false, __ATOMIC_RELEASE);
	return true;
}

static bool irq_action_remaining_handler(unsigned int irq, void *arg)
{
	struct irq_action_lifetime_state *state = arg;

	(void)irq;
	__atomic_store_n(&state->remaining_called, true, __ATOMIC_RELEASE);
	return true;
}

static int irq_action_lifetime_worker_run(void *arg)
{
	struct irq_action_lifetime_worker *worker = arg;
	struct irq_action_lifetime_state *state = worker->state;
	int r = 0;

	if (!worker->reaper) {
		(void)irq_dispatch_actions(&state->desc, 1);
		__atomic_store_n(&state->reader_done, true, __ATOMIC_RELEASE);
		return 0;
	}
	while (!__atomic_load_n(&state->handler_entered, __ATOMIC_ACQUIRE) &&
	       !__atomic_load_n(&state->stop, __ATOMIC_ACQUIRE))
		task_yield();
	if (__atomic_load_n(&state->stop, __ATOMIC_ACQUIRE))
		goto out;
	if (!irq_action_unlink(&state->desc, &state->action)) {
		r = ENOENT;
		goto out;
	}
	__atomic_store_n(&state->unlinked, true, __ATOMIC_RELEASE);
	if (!irq_action_synchronize_reap(&state->desc, &state->action))
		r = EIO;
	else
		__atomic_store_n(&state->reclaimed, true, __ATOMIC_RELEASE);
out:
	state->reaper_error = r;
	__atomic_store_n(&state->reaper_done, true, __ATOMIC_RELEASE);
	return r;
}

static int irq_action_lifetime_selftest(void)
{
	struct irq_action_lifetime_state state = {0};
	struct irq_action_lifetime_worker workers[2] = {
		{.state = &state, .reaper = false},
		{.state = &state, .reaper = true},
	};
	task *threads[2] = {NULL, NULL};
	bool started[2] = {false, false};
	unsigned int cpu_ids[2] = {0}, found = 0;
	cpu *current = cpu_get_current();
	u64 deadline;
	int code, r = 0;

	for (unsigned int i = 0; i < ARRAYLEN(cpus_virt_map); i++) {
		cpu *c = cpus_virt_map[i];

		if (!c || c->status != CPU_RUNNING || (current && c == current))
			continue;
		if (found < ARRAYLEN(cpu_ids))
			cpu_ids[found++] = c->index;
	}
	if (found < ARRAYLEN(cpu_ids))
		return ENOTSUP;
	state.desc.enabled = true;
	state.desc.actions = &state.action;
	state.action.fn = irq_action_lifetime_handler;
	state.action.arg = &state;
	state.action.name = "lifetime-target";
	state.action.next = &state.remaining;
	state.action.allocated = true;
	state.remaining.fn = irq_action_remaining_handler;
	state.remaining.arg = &state;
	state.remaining.name = "shared-peer";
	state.remaining.allocated = true;
	threads[0] = task_create_kernel_ex("irq-action-reader",
					   irq_action_lifetime_worker_run, &workers[0],
					   TASK_PRIORITY_DEFAULT, false);
	threads[1] = task_create_kernel_ex("irq-action-reaper",
					   irq_action_lifetime_worker_run, &workers[1],
					   TASK_PRIORITY_DEFAULT, false);
	if (!threads[0] || !threads[1]) {
		r = errno ? errno : ENOMEM;
		goto out;
	}
	r = task_bind_cpu(threads[0], (int)cpu_ids[0]);
	if (r)
		goto out;
	r = task_bind_cpu(threads[1], (int)cpu_ids[1]);
	if (r)
		goto out;
	r = task_start(threads[0]);
	if (r)
		goto out;
	started[0] = true;
	r = task_start(threads[1]);
	if (r)
		goto out;
	started[1] = true;
	deadline = timer_read_milliseconds() + IRQ_ACTION_LIFETIME_TIMEOUT_MS;
	while (!__atomic_load_n(&state.unlinked, __ATOMIC_ACQUIRE) &&
	       !__atomic_load_n(&state.reaper_done, __ATOMIC_ACQUIRE)) {
		if (timer_read_milliseconds() >= deadline) {
			r = ETIMEDOUT;
			goto out;
		}
		task_yield();
	}
	if (!__atomic_load_n(&state.unlinked, __ATOMIC_ACQUIRE)) {
		r = state.reaper_error ? state.reaper_error : EIO;
		goto out;
	}
	if (__atomic_load_n(&state.reaper_done, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&state.reclaimed, __ATOMIC_ACQUIRE)) {
		log_error("FAIL: reaper cleared a shared action while its handler was active");
		r = EIO;
		goto out;
	}
	if (__atomic_load_n(&state.desc.actions, __ATOMIC_ACQUIRE) != &state.remaining ||
	    __atomic_load_n(&state.action.fn, __ATOMIC_ACQUIRE) !=
		irq_action_lifetime_handler || state.action.arg != &state ||
	    __atomic_load_n(&state.action.next, __ATOMIC_ACQUIRE) != &state.remaining) {
		log_error("FAIL: unlink changed data held by a shared action reader");
		r = EIO;
		goto out;
	}
	if (!__atomic_load_n(&state.callback_valid, __ATOMIC_ACQUIRE)) {
		log_error("FAIL: handler observed cleared shared action data");
		r = EIO;
		goto out;
	}
	__atomic_store_n(&state.release_handler, true, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&state.reader_done, __ATOMIC_ACQUIRE) ||
	       !__atomic_load_n(&state.reaper_done, __ATOMIC_ACQUIRE)) {
		if (timer_read_milliseconds() >= deadline) {
			r = ETIMEDOUT;
			goto out;
		}
		task_yield();
	}
	if (state.reaper_error || !__atomic_load_n(&state.reclaimed, __ATOMIC_ACQUIRE) ||
	    !__atomic_load_n(&state.remaining_called, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&state.desc.readers, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&state.desc.actions, __ATOMIC_ACQUIRE) != &state.remaining ||
	    __atomic_load_n(&state.action.fn, __ATOMIC_ACQUIRE) || state.action.arg ||
	    __atomic_load_n(&state.action.next, __ATOMIC_ACQUIRE)) {
		log_error("FAIL: shared action was not reclaimed after its reader left");
		r = state.reaper_error ? state.reaper_error : EIO;
	}
out:
	__atomic_store_n(&state.stop, true, __ATOMIC_RELEASE);
	__atomic_store_n(&state.release_handler, true, __ATOMIC_RELEASE);
	for (unsigned int i = 0; i < ARRAYLEN(threads); i++) {
		if (!threads[i])
			continue;
		if (started[i]) {
			code = task_join(threads[i], NULL);
		} else {
			task_free(threads[i]);
			continue;
		}
		if (!r)
			r = code;
	}
	return r;
}

REGISTER_DRIVER_SELFTEST(irq_action_lifetime, "irq-action-race",
			 "IRQ action reader/reaper ordering", irq_action_lifetime_selftest,
			 SELFTEST_DEFAULT | SELFTEST_ALLOW_ENOTSUP);
