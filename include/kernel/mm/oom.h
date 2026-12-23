/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Out-of-memory victim scoring
 *
 */

#ifndef _KERNEL_OOM_H
#define _KERNEL_OOM_H
#ifdef __cplusplus
extern "C"{
#endif

struct task;
struct cgroup;

#if defined(HAVE_task)&&defined(HAVE_size_t)&&defined(HAVE_uint64_t)&&defined(HAVE_bool)
// true when killing t can release a userspace address space
extern bool oom_task_eligible(task*t,task*requester);

// resident-memory score; zero means the task is not a candidate
extern uint64_t oom_task_score(task*t,size_t total_pages);

// deterministic selection over a caller-owned vector, returns a borrowed task
extern task*oom_select_from(task**tasks,size_t count,task*requester);

// select from the scheduler task list, returning one reference to the caller
extern task*oom_select_victim(task*requester);

#endif

#if defined(HAVE_bool)&&defined(HAVE_uint32_t)
/* Kill one selected address space and wait boundedly for its pages to leave. */
extern bool oom_handle_allocation(unsigned order,uint32_t alloc_flags);
extern size_t oom_handle_allocation_in(
	struct cgroup*cg,struct task*requester,unsigned order,uint32_t alloc_flags,
	bool*requester_killed,bool*retry
);

#if defined(HAVE_uint64_t)
#define OOM_REPORT_INTERVAL_MS 5000

typedef struct oom_report_limit{
	uint64_t shortage,since,skipped;
	bool reported;
}oom_report_limit;

/*
 * Whether an event without a victim is logged, and how many before it were not.
 * The first of each shortage always is.
 */
extern bool oom_report_due(oom_report_limit*limit,uint64_t shortage,uint64_t now,uint64_t*skipped);
extern uint64_t oom_event_count(void);
#endif
#endif

#ifdef __cplusplus
}
#endif
#endif
