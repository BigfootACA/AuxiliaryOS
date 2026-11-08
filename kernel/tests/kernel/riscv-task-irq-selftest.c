// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "riscv-task-irq-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/irq.h>
#include<kernel/task/context.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/soc/cpu.h>
#include<kernel/time/timer.h>
#include<irqflags.h>
#include<platform.h>

#define RISCV_TASK_IRQ_TIMEOUT_MS 10000U

struct riscv_irq_test_state {
	bool stop;
	bool fresh_seen;
	bool fresh_irq_enabled;
	unsigned int round;
	unsigned int peer_round;
};

static int riscv_irq_peer(void *arg)
{
	struct riscv_irq_test_state *state = arg;
	unsigned int seen = 0;

	state->fresh_irq_enabled = irq_enabled();
	__atomic_store_n(&state->fresh_seen, true, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&state->stop, __ATOMIC_ACQUIRE)) {
		unsigned int round = __atomic_load_n(&state->round, __ATOMIC_ACQUIRE);

		if (round > seen) {
			seen = round;
			__atomic_store_n(&state->peer_round, seen, __ATOMIC_RELEASE);
		}
		task_yield();
	}
	return 0;
}

static int riscv_task_irq_selftest(void)
{
	cpu_context ctx;
	cpu *current;
	task *peer;
	struct riscv_irq_test_state state = {0};
	int code = 0, join_error, r = 0;
	unsigned int i;
	bool started = false;
	u64 deadline;

	arch_task_init_context(&ctx);
	if (!(ctx.riscv.sstatus & RISCV_SSTATUS_SIE)) {
		log_error("FAIL: new kernel context enables supervisor interrupts");
		r = EIO;
		goto out;
	}
	if (!irq_enabled()) {
		log_error("FAIL: selftest task starts with supervisor interrupts enabled");
		r = EIO;
		goto out;
	}
	peer = task_create_kernel_ex("riscv-irq-peer", riscv_irq_peer, &state,
				     TASK_PRIORITY_DEFAULT, false);
	if (!peer) {
		r = errno ? errno : ENOMEM;
		goto out;
	}
	current = cpu_get_current();
	if (!current) {
		task_free(peer);
		r = ENODEV;
		goto out;
	}
	r = task_bind_cpu(peer, (int)current->index);
	if (r) {
		task_free(peer);
		goto out;
	}
	r = task_start(peer);
	if (r) {
		task_free(peer);
		goto out;
	}
	started = true;
	deadline = timer_read_milliseconds() + RISCV_TASK_IRQ_TIMEOUT_MS;
	while (!__atomic_load_n(&state.fresh_seen, __ATOMIC_ACQUIRE)) {
		if (timer_read_milliseconds() >= deadline) {
			r = ETIMEDOUT;
			goto out;
		}
		task_yield();
	}
	if (!state.fresh_irq_enabled) {
		log_error("FAIL: fresh kernel context starts with supervisor interrupts disabled");
		r = EIO;
		goto out;
	}
	for (i = 0; i < 8; i++) {
		unsigned int round = i + 1;

		arch_local_irq_disable();
		__atomic_store_n(&state.round, round, __ATOMIC_RELEASE);
		while (__atomic_load_n(&state.peer_round, __ATOMIC_ACQUIRE) < round) {
			if (timer_read_milliseconds() >= deadline) {
				arch_local_irq_enable();
				r = ETIMEDOUT;
				goto out;
			}
			task_yield();
			if (!arch_irqs_disabled()) {
				arch_local_irq_enable();
				log_error("FAIL: task switch lost the saved interrupt mask");
				r = EIO;
				goto out;
			}
		}
		if (!arch_irqs_disabled()) {
			arch_local_irq_enable();
			log_error("FAIL: task switch lost the saved interrupt mask");
			r = EIO;
			goto out;
		}
		arch_local_irq_enable();
	}
out:
	if (started) {
		__atomic_store_n(&state.stop, true, __ATOMIC_RELEASE);
		join_error = task_join(peer, &code);
		started = false;
		if (!r)
			r = join_error;
		if (!r)
			r = code;
	}
	return r;
}

REGISTER_DRIVER_SELFTEST(riscv_task_irq, "riscv-task-irq",
			 "RISC-V task interrupt context", riscv_task_irq_selftest,
			 SELFTEST_DEFAULT);
