/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The immutable bundle of namespaces a task lives in.
 *
 * The user namespace is derived from credentials and the active PID
 * namespace belongs to the PID object, so neither has a mutable slot here.
 * Clone shares the whole bundle; unshare or setns prepares a fresh one and
 * installs it as the task's next context.
 */
#ifndef _KERNEL_NS_NSPROXY_H
#define _KERNEL_NS_NSPROXY_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/ns/namespace.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct nsproxy nsproxy;
typedef struct task task;

struct nsproxy{
	int refs;
	ns_common*ns[NS_INDEX_MAX];
};

extern nsproxy*nsproxy_initial(void);
extern nsproxy*nsproxy_get(nsproxy*proxy);
extern void nsproxy_put(nsproxy*proxy);

/*
 * A proxy for a child or for the caller after unshare.  flags carries the
 * CLONE_NEW* bits; when none do, the parent's proxy is returned referenced.
 * Unsupported or disabled types fail with EINVAL.
 */
extern int nsproxy_prepare(nsproxy*parent,uint64_t flags,nsproxy**out);
/* Copy parent with one descriptor replaced by the referenced ns. */
extern int nsproxy_replace(nsproxy*parent,uint8_t index,ns_common*ns,nsproxy**out);
/* Referenced proxy owned by tsk, or NULL. */
extern nsproxy*task_nsproxy_get(task*tsk);
extern int task_nsproxy_install(task*tsk,nsproxy*proxy);

extern int ns_flags_supported(uint64_t flags);
extern bool ns_flag_enabled(uint32_t flag);
#ifdef __cplusplus
}
#endif
#endif
