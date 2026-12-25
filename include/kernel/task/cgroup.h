/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Control groups, version 2, without controllers: a tree of groups every
 * task is in one of, which is how a service manager knows every process a
 * service started, wherever it went with setsid or a double fork. A child
 * starts in its parent's group; writing a pid to cgroup.procs moves its
 * whole process. cgroup.events says whether anything is left below a
 * group, and cgroup.kill ends all of it. The tree is the cgroup2
 * filesystem, mounted at /sys/fs/cgroup. The native cgroup.signal extension
 * signals referenced members without looking their process ids up again.
 */
#ifndef _KERNEL_TASK_CGROUP_H
#define _KERNEL_TASK_CGROUP_H
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<sys/types.h>
#include<kernel/task/cpumask.h>
#include<kernel/mm/nodemask.h>

struct task;
struct page;
struct perm_cred;
typedef struct cgroup cgroup;
extern cgroup cgroup_root;

/*
 * What a fork saw of the group its child started in: the group, held, how
 * many kills had begun on it and above, and whether one was going on.
 */
typedef struct cgroup_forked{
	cgroup*cg;
	uint64_t kills;
	bool killing;
}cgroup_forked;

/*
 * kernel/fs/cgroup/core.c: child starts in parent's group, or the root,
 * and once it is started, cgroup_task_started is told what the fork saw:
 * a kill of that group going on then, or begun since, kills it too, as
 * does one going on where it is now, and a thread whose process moved
 * meanwhile moves after it.
 */
extern void cgroup_task_fork(struct task*child,struct task*parent,cgroup_forked*seen);
extern void cgroup_task_started(struct task*child,struct task*parent,cgroup_forked*seen);
/*
 * The same for a process the kernel starts itself: child starts in cg,
 * and cgroup_task_started is told of it with no parent. ENOENT when cg
 * has been removed.
 */
extern int cgroup_task_fork_into(struct task*child,cgroup*cg,cgroup_forked*seen);
// what the fork saw, for a child that never started
extern void cgroup_forked_release(cgroup_forked*seen);
// a task ending no longer populates its group
extern void cgroup_task_exit(struct task*t);
// the task is freed: let go of its group
extern void cgroup_task_release(struct task*t);
/*
 * The path of t's group below the root, "/" for the root itself, as
 * /proc/PID/cgroup says it after "0::".
 */
extern int cgroup_task_path(struct task*t,char*buf,size_t len);
/* Referenced group a task is in, or the root. */
extern cgroup*cgroup_task_get(struct task*t);
extern bool cgroup_task_in(struct task*t,cgroup*root);
/* Referenced group the current task is in, or NULL without a task. */
extern cgroup*cgroup_current(void);
extern cgroup*cgroup_root_get(void);
extern cgroup*cgroup_get(cgroup*cg);
extern void cgroup_put(cgroup*cg);
extern int cgroup_path(cgroup*cg,char*buf,size_t len);
/* Make a group below parent; without cred the current task's applies. *out is referenced. */
extern int cgroup_mkdir(cgroup*parent,const char*name,cgroup**out,
	const struct perm_cred*cred);
extern int cgroup_rmdir(cgroup*cg,const struct perm_cred*cred);
// SIGKILL to every task in cg and below, and to what they fork meanwhile
extern int cgroup_kill(cgroup*cg,const struct perm_cred*cred);
/* Wait until no task runs in cg or below: ETIMEDOUT after ms, which 0 makes for ever. */
extern int cgroup_wait_empty(cgroup*cg,uint64_t ms);
// kernel/fs/cgroup/fs.c: mount the cgroup2 filesystem at /sys/fs/cgroup
extern int cgroup_init(void);
enum cgroup_cpuset_file{
	CGROUP_CPUSET_CPUS,
	CGROUP_CPUSET_CPUS_EFFECTIVE,
	CGROUP_CPUSET_MEMS,
	CGROUP_CPUSET_MEMS_EFFECTIVE,
	CGROUP_CPUSET_SUBTREE,
};
/* Effective cpuset state for allocation and scheduler admission. */
extern int cgroup_task_mems_allowed(struct task*t,nodemask_t*mask);
extern int cgroup_task_cpus_allowed(struct task*t,cpumask_t*mask);
extern int cgroup_cpuset_refresh(struct cgroup*cg);
extern int cgroup_cpuset_set(
	struct cgroup*cg,enum cgroup_cpuset_file kind,const char*buffer,size_t size,
	const struct perm_cred*cred
);
extern int cgroup_cpuset_text(
	struct cgroup*cg,enum cgroup_cpuset_file kind,char*buffer,size_t size
);

/* Memory controller accounting for resident anonymous and file-backed pages. */
enum cgroup_memory_kind{
	CGROUP_MEMORY_ANON,
	CGROUP_MEMORY_FILE,
};
extern int cgroup_memory_charge_page(
	struct page*page,enum cgroup_memory_kind kind
);
extern int cgroup_memory_charge_page_to(
	struct page*page,enum cgroup_memory_kind kind,struct cgroup*origin
);
extern int cgroup_memory_charge_page_to_with_limit(
	struct page*page,enum cgroup_memory_kind kind,struct cgroup*origin,
	struct cgroup**limit
);
/* Kernel memory with no page of its own to charge, such as a library's heap. */
typedef struct cgroup_memory_reservation cgroup_memory_reservation;
/* Charge bytes to the current group, ENOMEM beyond its limit; *out stays NULL where nothing is accounted. */
extern int cgroup_memory_reserve(size_t bytes,cgroup_memory_reservation**out);
extern void cgroup_memory_unreserve(cgroup_memory_reservation*reservation);
extern struct cgroup*cgroup_memory_page_group(struct page*page);
extern enum cgroup_memory_kind cgroup_memory_page_kind(struct page*page);
/* Return the live memory-accounting target for a store in flight. */
extern struct cgroup*cgroup_memory_store_target(struct cgroup*origin);
extern void cgroup_memory_offline(struct cgroup*cg,struct cgroup*parent);
extern size_t cgroup_memory_reclaim_file_cache(struct cgroup*cg,size_t pages);
extern bool cgroup_memory_oom(struct cgroup*cg);
extern int cgroup_memory_oom_result(
	struct cgroup*cg,struct task*requester,bool*requester_killed,bool*retry
);
/* Make room before entering a fault path; returns the hit limit with a ref. */
extern int cgroup_memory_prepare_for(size_t bytes,struct cgroup**limit);
extern int cgroup_memory_prepare(size_t bytes);
extern int cgroup_memory_charge_page_with_limit(
	struct page*page,enum cgroup_memory_kind kind,struct cgroup**limit
);
extern void cgroup_memory_uncharge_page(struct page*page);
extern void cgroup_memory_transfer_page(struct page*from,struct page*to);
extern void cgroup_memory_set_file_reclaim(
	struct page*page,bool(*reclaim)(struct page*page,bool from_cache),void*data
);
extern void cgroup_memory_set_file_reclaim_ref(
	struct page*page,bool(*reclaim)(struct page*page,bool from_cache),void*data,
	void(*put)(void*data)
);
extern void cgroup_memory_set_file_reclaim_ref_active(
	struct page*page,bool(*reclaim)(struct page*page,bool from_cache),void*data,
	void(*get)(void*data),void(*put)(void*data),void(*active_put)(void*data)
);
/* Detach a reclaim owner while a caller holds an unrelated spinlock. */
extern void cgroup_memory_clear_file_reclaim_deferred(
	struct page*page,void(**put)(void*data),void**data
);
extern void cgroup_memory_clear_file_reclaim(struct page*page);
extern void*cgroup_memory_file_data(struct page*page);
extern bool cgroup_memory_file_reclaimable(struct page*page);
extern bool cgroup_memory_drop_file_cache(struct page*page,bool from_cache);
extern bool cgroup_memory_page_in(struct page*page,cgroup*root);
extern size_t cgroup_memory_reclaim(cgroup*cg,size_t bytes);
extern int cgroup_memory_set_max(cgroup*cg,const char*buffer,size_t size);
enum cgroup_memory_file{
	CGROUP_MEMORY_CURRENT,
	CGROUP_MEMORY_MAX,
	CGROUP_MEMORY_EVENTS,
	CGROUP_MEMORY_STAT,
	CGROUP_MEMORY_PEAK,
	CGROUP_MEMORY_RECLAIM,
};
extern int cgroup_memory_text(
	cgroup*cg,enum cgroup_memory_file kind,char*buffer,size_t size
);
extern int cgroup_memory_reclaim_write(
	cgroup*cg,const char*buffer,size_t size
);

#endif
