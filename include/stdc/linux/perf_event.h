/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible performance event userspace ABI.
 */

#ifndef _UAPI_LINUX_PERF_EVENT_H
#define _UAPI_LINUX_PERF_EVENT_H

#include<assert.h>
#include<linux/types.h>
#include<sys/ioctl.h>

enum perf_type_id{
	PERF_TYPE_HARDWARE=0,
	PERF_TYPE_SOFTWARE=1,
	PERF_TYPE_TRACEPOINT=2,
	PERF_TYPE_HW_CACHE=3,
	PERF_TYPE_RAW=4,
	PERF_TYPE_BREAKPOINT=5,
	PERF_TYPE_MAX,
};

enum perf_hw_id{
	PERF_COUNT_HW_CPU_CYCLES=0,
	PERF_COUNT_HW_INSTRUCTIONS=1,
	PERF_COUNT_HW_CACHE_REFERENCES=2,
	PERF_COUNT_HW_CACHE_MISSES=3,
	PERF_COUNT_HW_BRANCH_INSTRUCTIONS=4,
	PERF_COUNT_HW_BRANCH_MISSES=5,
	PERF_COUNT_HW_BUS_CYCLES=6,
	PERF_COUNT_HW_STALLED_CYCLES_FRONTEND=7,
	PERF_COUNT_HW_STALLED_CYCLES_BACKEND=8,
	PERF_COUNT_HW_REF_CPU_CYCLES=9,
	PERF_COUNT_HW_MAX,
};

enum perf_hw_cache_id{
	PERF_COUNT_HW_CACHE_L1D=0,
	PERF_COUNT_HW_CACHE_L1I=1,
	PERF_COUNT_HW_CACHE_LL=2,
	PERF_COUNT_HW_CACHE_DTLB=3,
	PERF_COUNT_HW_CACHE_ITLB=4,
	PERF_COUNT_HW_CACHE_BPU=5,
	PERF_COUNT_HW_CACHE_NODE=6,
	PERF_COUNT_HW_CACHE_MAX,
};

enum perf_hw_cache_op_id{
	PERF_COUNT_HW_CACHE_OP_READ=0,
	PERF_COUNT_HW_CACHE_OP_WRITE=1,
	PERF_COUNT_HW_CACHE_OP_PREFETCH=2,
	PERF_COUNT_HW_CACHE_OP_MAX,
};

enum perf_hw_cache_result_id{
	PERF_COUNT_HW_CACHE_RESULT_ACCESS=0,
	PERF_COUNT_HW_CACHE_RESULT_MISS=1,
	PERF_COUNT_HW_CACHE_RESULT_MAX,
};

enum perf_event_read_format{
	PERF_FORMAT_TOTAL_TIME_ENABLED=1U<<0,
	PERF_FORMAT_TOTAL_TIME_RUNNING=1U<<1,
	PERF_FORMAT_ID=1U<<2,
	PERF_FORMAT_GROUP=1U<<3,
	PERF_FORMAT_LOST=1U<<4,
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

struct perf_event_attr{
	__u32 type;
	__u32 size;
	__u64 config;
	union{
		__u64 sample_period;
		__u64 sample_freq;
	};
	__u64 sample_type;
	__u64 read_format;
	__u64 flags;
	union{
		__u32 wakeup_events;
		__u32 wakeup_watermark;
	};
	__u32 bp_type;
	union{
		__u64 bp_addr;
		__u64 config1;
	};
	union{
		__u64 bp_len;
		__u64 config2;
	};
	__u64 branch_sample_type;
	__u64 sample_regs_user;
	__u32 sample_stack_user;
	__s32 clockid;
	__u64 sample_regs_intr;
	__u32 aux_watermark;
	__u16 sample_max_stack;
	__u16 reserved1;
	__u32 aux_sample_size;
	__u32 aux_action;
	__u64 sig_data;
	__u64 config3;
};

static_assert(sizeof(struct perf_event_attr)==PERF_ATTR_SIZE_VER8,"perf_event_attr ABI size mismatch");

/* perf_event_attr bitfield positions, exposed as masks for C and assembly. */
#define PERF_ATTR_DISABLED       (1ULL<<0)
#define PERF_ATTR_INHERIT        (1ULL<<1)
#define PERF_ATTR_PINNED         (1ULL<<2)
#define PERF_ATTR_EXCLUSIVE      (1ULL<<3)
#define PERF_ATTR_EXCLUDE_USER   (1ULL<<4)
#define PERF_ATTR_EXCLUDE_KERNEL (1ULL<<5)
#define PERF_ATTR_EXCLUDE_HV     (1ULL<<6)
#define PERF_ATTR_EXCLUDE_IDLE   (1ULL<<7)
#define PERF_ATTR_FREQ           (1ULL<<10)
#define PERF_ATTR_ENABLE_ON_EXEC (1ULL<<12)
#define PERF_ATTR_TASK           (1ULL<<13)

/*
 * Sampling: an event opened with sample_type and a sample_period notes where
 * its task was each time the period runs out. Its read() hands those out as
 * struct perf_sample records, oldest first, rather than a count; there is no
 * ring to map. lost counts the samples dropped while nobody read.
 */
#define PERF_SAMPLE_IP   (1ULL<<0)
#define PERF_SAMPLE_TID  (1ULL<<1)
#define PERF_SAMPLE_TIME (1ULL<<2)

#define PERF_SAMPLE_KERNEL (1U<<0)

struct perf_sample{
	__u64 ip;
	/* the link register of the task's user frame: in a leaf such as a syscall stub, who called it */
	__u64 caller;
	/* nanoseconds of the monotonic clock */
	__u64 time;
	__u32 pid;
	__u32 tid;
	/* PERF_SAMPLE_KERNEL: ip is in the kernel */
	__u32 flags;
	__u32 lost;
};

#define PERF_EVENT_IOC_ENABLE  _IO('$',0)
#define PERF_EVENT_IOC_DISABLE _IO('$',1)
#define PERF_EVENT_IOC_REFRESH _IO('$',2)
#define PERF_EVENT_IOC_RESET   _IO('$',3)
#define PERF_EVENT_IOC_PERIOD  _IOW('$',4,__u64)
#define PERF_EVENT_IOC_ID      _IOR('$',7,__u64*)

#define PERF_IOC_FLAG_GROUP (1U<<0)

#define PERF_FLAG_FD_NO_GROUP (1UL<<0)
#define PERF_FLAG_FD_OUTPUT   (1UL<<1)
#define PERF_FLAG_PID_CGROUP  (1UL<<2)
#define PERF_FLAG_FD_CLOEXEC  (1UL<<3)

#endif
