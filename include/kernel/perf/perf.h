/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_PERF_H
#define _KERNEL_PERF_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <linux/perf_event.h>
#include <kernel/core/spinlock.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PERF_EVENT_FLAG_USER_READ_CNT (1U << 0)

/* Internal PMU placement flags. These are deliberately separate from the
 * public attr flags because a raw event may use the same numeric encoding as
 * an architectural fixed counter event. */
#define PERF_EVENT_HW_CYCLE      (1U << 0)
#define PERF_EVENT_HW_COUNTER_64 (1U << 1)
#define PERF_EVENT_HW_FILTER     (1U << 2)

/* Counter overflows one CPU takes in a second. Past its share of a tick an event waits for the next. */
#define PERF_CPU_MAX_OVERFLOWS 25000U

typedef struct perf_pmu perf_pmu;
typedef struct perf_event perf_event;
typedef struct perf_pmu_ops perf_pmu_ops;
typedef struct perf_task_event perf_task_event;
typedef void (*perf_overflow_fn)(perf_event *event, void *arg);

struct perf_pmu_ops {
	bool (*supports_cpu)(perf_pmu *pmu, unsigned cpu);
	int (*event_init)(perf_event *event);
	int (*add)(perf_event *event, unsigned flags);
	void (*del)(perf_event *event, unsigned flags);
	void (*start)(perf_event *event, unsigned flags);
	void (*stop)(perf_event *event, unsigned flags);
	uint64_t (*read)(perf_event *event);
	void (*reset)(perf_event *event);
	bool (*handle_irq)(perf_pmu *pmu);
};

struct perf_pmu {
	char name[40];
	uint32_t type;
	unsigned counter_count;
	const perf_pmu_ops *ops;
	void *private;
	spinlock lock;
	unsigned active_events;
	unsigned users;
	bool registered;
};

struct perf_event {
	perf_pmu *pmu;
	struct perf_event_attr attr;
	uint64_t config;
	uint64_t count;
	uint64_t last_count;
	uint64_t period;
	uint64_t overflow_count;
	int index;
	unsigned cpu;
	uint32_t hw_flags;
	bool added;
	bool enabled;
	bool automatic_pmu;
	bool throttled;
	perf_event *throttle_next;
	perf_overflow_fn overflow;
	void *overflow_arg;
	void *private;
};

extern int perf_pmu_register(perf_pmu *pmu);
extern int perf_pmu_unregister(perf_pmu *pmu);
extern perf_pmu *perf_pmu_default(void);
extern unsigned perf_pmu_count(void);

extern int perf_event_init(
	perf_event *event, const struct perf_event_attr *attr,perf_pmu *pmu
);
extern int perf_event_add(perf_event *event, unsigned flags);
extern int perf_event_del(perf_event *event, unsigned flags);
extern int perf_event_start(perf_event *event, unsigned flags);
extern int perf_event_activate(perf_event *event, unsigned flags);
extern int perf_event_stop(perf_event *event, unsigned flags);
extern uint64_t perf_event_read(perf_event *event);
extern int perf_event_reset(perf_event *event);
extern void perf_event_set_overflow(perf_event *event, perf_overflow_fn fn, void *arg);
extern void perf_event_overflow(perf_event *event);
extern bool perf_pmu_handle_irq(perf_pmu *pmu);
/* Start the events this CPU held back. Its scheduler tick calls this. */
extern void perf_tick(void);

/* Task scheduler hooks used by task-scoped perf_event_open descriptors. */
struct task;
extern void perf_task_sched_in(struct task *task);
extern void perf_task_sched_out(struct task *task);
extern void perf_task_exit(struct task *task);

#ifdef __cplusplus
}
#endif
#endif
