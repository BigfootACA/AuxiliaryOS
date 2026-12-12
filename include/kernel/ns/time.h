/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Time namespace: offsets for the clocks a task observes.
 */
#ifndef _KERNEL_NS_TIME_H
#define _KERNEL_NS_TIME_H
#include<defines.h>
#include<stdint.h>
#include<time.h>
#include<kernel/core/spinlock.h>
#include<kernel/ns/namespace.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct time_namespace time_namespace;
typedef struct time_offset time_offset;
struct time_offset{
	int64_t sec;
	int64_t nsec;
};
struct time_namespace{
	ns_common ns;
	spinlock lock;
	time_offset monotonic;
	time_offset boottime;
	bool frozen;
};

extern time_namespace*time_ns_current(void);
extern time_namespace*time_ns_task(struct task*tsk);
extern time_namespace*time_ns_for_children(struct task*tsk);
extern int time_ns_offset(time_namespace*ns,clockid_t clock,time_offset*out);
extern uint64_t time_ns_add_boottime(uint64_t nanoseconds);
extern int time_ns_set_offsets(time_namespace*ns,const time_offset*monotonic,
	const time_offset*boottime);
extern void time_ns_freeze(time_namespace*ns);
extern int time_namespace_apply(clockid_t clock,timespec*value);
#ifdef __cplusplus
}
#endif
#endif
