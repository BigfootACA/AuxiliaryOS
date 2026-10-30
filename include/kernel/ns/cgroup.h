/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Cgroup namespace: only the relative cgroup root view is isolated.
 * Controllers and resource accounting remain global.
 */
#ifndef _KERNEL_NS_CGROUP_H
#define _KERNEL_NS_CGROUP_H
#include<defines.h>
#include<kernel/ns/namespace.h>
#include<kernel/task/cgroup.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct cgroup_namespace cgroup_namespace;
struct cgroup_namespace{
	ns_common ns;
	/* Paths are relative to this group; it is not a resource boundary. */
	cgroup*root;
};

/* Referenced current namespace; the caller drops it with ns_put(). */
extern cgroup_namespace*cgroup_ns_current(void);
extern cgroup*cgroup_ns_root(cgroup_namespace*ns);
extern int cgroup_relative_path(cgroup*root,cgroup*cg,char*buf,size_t len);
#ifdef __cplusplus
}
#endif
#endif
