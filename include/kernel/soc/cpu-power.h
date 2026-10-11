/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_SOC_CPU_POWER_H
#define KERNEL_SOC_CPU_POWER_H

#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/handoff.h>

typedef struct cpu_powerdown cpu_powerdown;
typedef struct cpu_shutdown_plan cpu_shutdown_plan;

typedef struct cpu_powerdown_ops{
	/* Executed locally with IRQs masked; success must never return. */
	int(*power_off)(const cpu_powerdown*request);
	/* Firmware/hardware confirmation, not the software CPU status flag. */
	int(*is_off)(const cpu_powerdown*request,bool*off);
}cpu_powerdown_ops;

struct cpu_powerdown{
	const cpu_powerdown_ops*ops;
	uint64_t identity;
	uint64_t data[4];
};

extern cpu_shutdown_plan*cpu_shutdown_prepare(void);
extern int cpu_shutdown_arm(cpu_shutdown_plan*plan,sched_handoff*handoff);
extern int cpu_shutdown_destroy(cpu_shutdown_plan*plan);
/* Only after scheduler commit. A failure cannot resume the old host. */
extern int cpu_shutdown_execute(cpu_shutdown_plan*plan,uint64_t timeout_ms);
extern size_t cpu_shutdown_count(const cpu_shutdown_plan*plan);

#endif
