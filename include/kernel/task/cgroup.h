/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Control groups, version 2, without controllers: a tree of groups every
 * task is in one of, which is how a service manager knows every process a
 * service started, wherever it went with setsid or a double fork. A child
 * starts in its parent's group; writing a pid to cgroup.procs moves its
 * whole process. cgroup.events says whether anything is left below a
 * group, and cgroup.kill ends all of it. The tree is the cgroup2
 * filesystem, mounted at /sys/fs/cgroup.
 */
#ifndef _KERNEL_TASK_CGROUP_H
#define _KERNEL_TASK_CGROUP_H
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<sys/types.h>

struct task;
typedef struct cgroup cgroup;

/*
 * kernel/fs/cgroup/core.c: child starts in parent's group, or the root,
 * and once it is started, cgroup_task_started is told what this returned:
 * a group killed meanwhile kills it too, and a thread whose process moved
 * meanwhile moves after it.
 */
extern uint64_t cgroup_task_fork(struct task*child,struct task*parent);
extern void cgroup_task_started(struct task*child,struct task*parent,uint64_t forked);
// a task ending no longer populates its group
extern void cgroup_task_exit(struct task*t);
// the task is freed: let go of its group
extern void cgroup_task_release(struct task*t);
/*
 * The path of t's group below the root, "/" for the root itself, as
 * /proc/PID/cgroup says it after "0::".
 */
extern int cgroup_task_path(struct task*t,char*buf,size_t len);
// kernel/fs/cgroup/fs.c: mount the cgroup2 filesystem at /sys/fs/cgroup
extern int cgroup_init(void);

#endif
