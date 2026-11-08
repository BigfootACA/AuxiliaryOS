/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * PID namespaces own a number space and a parent chain.  A task keeps its
 * number in every ancestor namespace so that a parent can still name a
 * child that is PID 1 in a new namespace.
 */
#ifndef _KERNEL_NS_PID_H
#define _KERNEL_NS_PID_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/pid-number.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct pid_namespace pid_namespace;
struct task;
struct pid_namespace{
	ns_common ns;
	pid_namespace*parent;
	uint8_t level;
	uint32_t next_pid;
	/* PID 1 has ended; no new numbers may be handed out here. */
	bool dying;
};
extern pid_namespace*pid_ns_initial(void);
/* The namespace a task is in now, referenced for the caller. */
extern pid_namespace*pid_ns_active_get(struct task*t);
static inline void pid_ns_put(pid_namespace*ns){
	if(ns)ns_put(&ns->ns);
}
extern uint32_t task_pid_nr(struct task*t,pid_namespace*ns);
extern uint32_t task_tgid_nr(struct task*t,pid_namespace*ns);
/* Match a namespace pointer without dereferencing a possibly stale object. */
extern uint32_t task_tgid_nr_ns_common(struct task*t,ns_common*ns);
/* Whether ns is ancestor itself or one of its descendants. */
extern bool pid_ns_is_descendant(pid_namespace*ns,pid_namespace*ancestor);
extern bool pid_ns_is_dying(pid_namespace*ns);
extern void pid_ns_set_dying(pid_namespace*ns);
/* Fill the child's numbers from its prepared nsproxy before it can run. */
extern int task_pid_ns_assign(struct task*child,struct task*parent,uint64_t flags);
/* Referenced task whose TID (thread) or TGID (process) is nr in ns. */
extern struct task*task_find_ns_get(pid_namespace*ns,uint32_t nr,bool thread);
extern struct task*task_find_vpid_get(uintn_t nr);
/* Process IDs visible in ns, for namespace-bound procfs enumeration. */
extern int task_pid_ns_snapshot(
	pid_namespace*ns,pid_t*out,size_t cap,size_t*written,size_t*total
);
#ifdef __cplusplus
}
#endif
#endif
