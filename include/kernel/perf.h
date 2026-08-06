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
#include <kernel/spinlock.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Keep the public event ids aligned with Linux perf_event_open. */
enum perf_type_id {
	PERF_TYPE_HARDWARE = 0,
	PERF_TYPE_SOFTWARE = 1,
	PERF_TYPE_TRACEPOINT = 2,
	PERF_TYPE_HW_CACHE = 3,
	PERF_TYPE_RAW = 4,
	PERF_TYPE_BREAKPOINT = 5,
	PERF_TYPE_MAX,
};

enum perf_hw_id {
	PERF_COUNT_HW_CPU_CYCLES = 0,
	PERF_COUNT_HW_INSTRUCTIONS = 1,
	PERF_COUNT_HW_CACHE_REFERENCES = 2,
	PERF_COUNT_HW_CACHE_MISSES = 3,
	PERF_COUNT_HW_BRANCH_INSTRUCTIONS = 4,
	PERF_COUNT_HW_BRANCH_MISSES = 5,
	PERF_COUNT_HW_BUS_CYCLES = 6,
	PERF_COUNT_HW_STALLED_CYCLES_FRONTEND = 7,
	PERF_COUNT_HW_STALLED_CYCLES_BACKEND = 8,
	PERF_COUNT_HW_REF_CPU_CYCLES = 9,
	PERF_COUNT_HW_MAX,
};

enum perf_hw_cache_id {
	PERF_COUNT_HW_CACHE_L1D = 0,
	PERF_COUNT_HW_CACHE_L1I = 1,
	PERF_COUNT_HW_CACHE_LL = 2,
	PERF_COUNT_HW_CACHE_DTLB = 3,
	PERF_COUNT_HW_CACHE_ITLB = 4,
	PERF_COUNT_HW_CACHE_BPU = 5,
	PERF_COUNT_HW_CACHE_NODE = 6,
	PERF_COUNT_HW_CACHE_MAX,
};

enum perf_hw_cache_op_id {
	PERF_COUNT_HW_CACHE_OP_READ = 0,
	PERF_COUNT_HW_CACHE_OP_WRITE = 1,
	PERF_COUNT_HW_CACHE_OP_PREFETCH = 2,
	PERF_COUNT_HW_CACHE_OP_MAX,
};

enum perf_hw_cache_result_id {
	PERF_COUNT_HW_CACHE_RESULT_ACCESS = 0,
	PERF_COUNT_HW_CACHE_RESULT_MISS = 1,
	PERF_COUNT_HW_CACHE_RESULT_MAX,
};

/* The first 64 bytes are the stable part of Linux perf_event_attr. */
struct perf_event_attr {
	uint32_t type;
	uint32_t size;
	uint64_t config;
	union {
		uint64_t sample_period;
		uint64_t sample_freq;
	};
	uint64_t sample_type;
	uint64_t read_format;
	uint64_t flags;
	union {
		uint32_t wakeup_events;
		uint32_t wakeup_watermark;
	};
	uint32_t bp_type;
	union {
		uint64_t bp_addr;
		uint64_t config1;
	};
	union {
		uint64_t bp_len;
		uint64_t config2;
	};
	uint64_t branch_sample_type;
	uint64_t sample_regs_user;
	uint32_t sample_stack_user;
	int32_t clockid;
	uint64_t sample_regs_intr;
	uint32_t aux_watermark;
	uint16_t sample_max_stack;
	uint16_t reserved1;
	uint32_t aux_sample_size;
	uint32_t aux_action;
	uint64_t sig_data;
	uint64_t config3;
};

#define PERF_ATTR_SIZE_VER0 64
#define PERF_ATTR_SIZE_VER1 72
#define PERF_ATTR_SIZE_VER2 80
#define PERF_ATTR_SIZE_VER3 96
#define PERF_ATTR_SIZE_VER4 104
#define PERF_ATTR_SIZE_VER5 112
#define PERF_ATTR_SIZE_VER6 120
#define PERF_ATTR_SIZE_VER7 128
#define PERF_ATTR_SIZE_VER8 136
static_assert(sizeof(struct perf_event_attr)==PERF_ATTR_SIZE_VER8,
	"perf_event_attr ABI size mismatch");

/* Attribute flags used by the core and the ARM PMU drivers. */
#define PERF_ATTR_DISABLED       (1ULL << 0)
#define PERF_ATTR_INHERIT        (1ULL << 1)
#define PERF_ATTR_PINNED         (1ULL << 2)
#define PERF_ATTR_EXCLUSIVE      (1ULL << 3)
#define PERF_ATTR_EXCLUDE_USER   (1ULL << 4)
#define PERF_ATTR_EXCLUDE_KERNEL (1ULL << 5)
#define PERF_ATTR_EXCLUDE_HV     (1ULL << 6)
#define PERF_ATTR_EXCLUDE_IDLE   (1ULL << 7)
#define PERF_ATTR_FREQ           (1ULL << 10)
#define PERF_ATTR_TASK           (1ULL << 13)

#define PERF_EVENT_FLAG_USER_READ_CNT (1U << 0)

/* Internal PMU placement flags. These are deliberately separate from the
 * public attr flags because a raw event may use the same numeric encoding as
 * an architectural fixed counter event. */
#define PERF_EVENT_HW_CYCLE      (1U << 0)
#define PERF_EVENT_HW_COUNTER_64 (1U << 1)
#define PERF_EVENT_HW_FILTER     (1U << 2)

typedef struct perf_pmu perf_pmu;
typedef struct perf_event perf_event;
typedef struct perf_pmu_ops perf_pmu_ops;
typedef void (*perf_overflow_fn)(perf_event *event, void *arg);

struct perf_pmu_ops {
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
	perf_overflow_fn overflow;
	void *overflow_arg;
	void *private;
};

int perf_pmu_register(perf_pmu *pmu);
int perf_pmu_unregister(perf_pmu *pmu);
perf_pmu *perf_pmu_default(void);
unsigned perf_pmu_count(void);

int perf_event_init(perf_event *event, const struct perf_event_attr *attr,
	perf_pmu *pmu);
int perf_event_add(perf_event *event, unsigned flags);
int perf_event_del(perf_event *event, unsigned flags);
int perf_event_start(perf_event *event, unsigned flags);
int perf_event_stop(perf_event *event, unsigned flags);
uint64_t perf_event_read(perf_event *event);
int perf_event_reset(perf_event *event);
void perf_event_set_overflow(perf_event *event, perf_overflow_fn fn, void *arg);
void perf_event_overflow(perf_event *event);
bool perf_pmu_handle_irq(perf_pmu *pmu);
int perf_selftest(void);

#ifdef __cplusplus
}
#endif
#endif
