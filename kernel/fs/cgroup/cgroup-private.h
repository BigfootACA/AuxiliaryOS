/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Control groups, see <kernel/task/cgroup.h>
 *
 * Every group is counted by the tasks in it, the handles open on it and
 * its children, which also keep their parent. A group removed with rmdir
 * leaves the tree at once and goes once the last of those lets it go.
 *
 * Lock order: cgroup_lock, then sched_lock. Nothing takes cgroup_lock
 * with sched_lock held.
 */
#ifndef _KERNEL_FS_CGROUP_PRIVATE_H
#define _KERNEL_FS_CGROUP_PRIVATE_H
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
// the scheduler's list of every task, which groups are found from
#include"../../task/task.h"
#include<kernel/task/task-api.h>
#include<kernel/task/cgroup.h>
#include<kernel/task/cpumask.h>
#include<kernel/mm/nodemask.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/perm.h>
#undef TAG
#define TAG "cgroup"

// how many groups deep below the root one may be, which is how deep a path is told
#define CGROUP_DEPTH_MAX 64
#define CGROUP_IDENTITY_PATH_MAX 1024

enum cg_kind{
	CG_DIR, CG_PROCS, CG_THREADS, CG_EVENTS, CG_KILL, CG_SIGNAL,
	CG_CONTROLLERS, CG_SUBTREE, CG_TYPE, CG_CPUSET_CPUS,
	CG_CPUSET_CPUS_EFFECTIVE, CG_CPUSET_MEMS, CG_CPUSET_MEMS_EFFECTIVE,
	CG_MEMORY_CURRENT, CG_MEMORY_MAX, CG_MEMORY_EVENTS, CG_MEMORY_STAT,
	CG_MEMORY_PEAK, CG_MEMORY_RECLAIM,
	CG_KINDS,
};

typedef struct cgroup_perm{
	uid_t uid;
	gid_t gid;
	mode_t mode;
}cgroup_perm;

struct cgroup{
	// the rest under cgroup_lock
	unsigned refs;
	cgroup*parent;
	list sibling;
	list_queue children;
	unsigned offline_children;
	// live tasks right in it, and in it and below
	size_t tasks;
	size_t populated;
	// bumped whenever populated goes from or to 0, which cgroup.events pollers wait for
	uint64_t events;
	/*
	 * cgroup.kill on it: how many began, and how many are going on, for
	 * a child forked meanwhile that the walk over tasks could not see
	 */
	uint64_t kills;
	unsigned killing;
	uint64_t id;
	bool removed;
	cgroup_perm perms[CG_KINDS];
	/* cpuset configured sets; empty means inherit from the parent. */
	cpumask_t cpuset_cpus;
	nodemask_t cpuset_mems;
	cpumask_t cpuset_cpus_effective;
	nodemask_t cpuset_mems_effective;
	uint64_t cpuset_generation;
	bool cpuset_subtree;
	/* Memory controller state; counters include descendants. */
	size_t memory_current;
	size_t memory_anon;
	size_t memory_file;
	size_t memory_peak;
	size_t memory_max;
	uint64_t memory_events_max;
	uint64_t memory_events_oom;
	uint64_t memory_events_oom_kill;
	bool memory_subtree;
	char name[FILE_NAME_MAX];
};

extern spinlock cgroup_lock;
extern cgroup cgroup_root;
// woken whenever any group's events change, see cgroup_events_wait in core.c
extern wait_queue cgroup_events_wait;

// ipcbus.c: tell subscribers that some group's population changed
extern void cgroup_ipcbus_events(void);

// core.c
extern cgroup*cgroup_get_locked(cgroup*cg);
extern bool cgroup_system_locked(cgroup*cg);
extern void cgroup_init_perms(cgroup*cg,uid_t uid,gid_t gid);
extern void cgroup_put(cgroup*cg);
extern cgroup*cgroup_child_locked(cgroup*parent,const char*name);
extern int cgroup_mkdir(cgroup*parent,const char*name,cgroup**out,
	const perm_cred*cred);
extern int cgroup_rmdir(cgroup*cg,const perm_cred*cred);
// move the process pid, or only the thread with threads, into cg
extern int cgroup_attach(cgroup*cg,pid_t pid,bool thread,const perm_cred*cred);
// SIGKILL to every task in cg and below
extern int cgroup_kill(cgroup*cg,const perm_cred*cred);
extern int cgroup_signal(cgroup*cg,int sig,const perm_cred*cred);
/*
 * The ids of the processes, or every thread with threads, right in cg:
 * up to cap of them, *count saying how many there are.
 */
extern size_t cgroup_list(cgroup*cg,bool threads,pid_t*out,size_t cap,size_t*count);
extern int cgroup_path(cgroup*cg,char*buf,size_t len);
extern int cgroup_cpuset_task_started(task*t);

// memory.c
extern int cgroup_memory_subtree_set(cgroup*cg,bool enable,bool disable);

#endif
