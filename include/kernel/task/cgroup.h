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
/* Referenced group the current task is in, or NULL without a task. */
extern cgroup*cgroup_current(void);
extern cgroup*cgroup_root_get(void);
extern cgroup*cgroup_get(cgroup*cg);
extern void cgroup_put(cgroup*cg);
extern int cgroup_path(cgroup*cg,char*buf,size_t len);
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
	struct cgroup*cg,enum cgroup_cpuset_file kind,const char*buffer,size_t size
);
extern int cgroup_cpuset_text(
	struct cgroup*cg,enum cgroup_cpuset_file kind,char*buffer,size_t size
);

#endif
