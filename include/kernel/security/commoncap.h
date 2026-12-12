/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_COMMONCAP_H
#define _KERNEL_SECURITY_COMMONCAP_H

#include <errno.h>
#include <kernel/ns/capable.h>
#include <kernel/task/task.h>
#include <kernel/task/ptrace.h>

#ifdef __cplusplus
extern "C" {
#endif

struct security_cred {
	void *security;
	uint32_t uid, euid, suid, gid, egid, sgid;
	uint64_t permitted, effective, inheritable, bounding, ambient;
	uint32_t securebits;
	bool keep_caps, no_new_privs;
	uint32_t ngroups, groups[TASK_NGROUPS];
};

static inline int cap_mask_capable(uint64_t effective, unsigned cap)
{
	return cap > NS_CAP_LAST || !(effective & (1ULL << cap)) ? EPERM : 0;
}

static inline int cap_capable(const struct task *task, unsigned cap)
{
	return cap_mask_capable(task ? task->cap_effective : 0, cap);
}

/*
 * Full root: real and effective uid 0 (both, on every path that asks), every
 * capability and the admin role.
 * The root shells of console, ssh, adb root and su hold it. Such a caller
 * also needs cap itself, so a dropped capability refuses it. Callers use
 * this one test to let it past a role check, never the unit or its name.
 */
static inline bool cred_is_full_admin(const task_ptrace_creds *cred, unsigned cap)
{
	return cred && cred->valid && cred->role == AUX_ROLE_ADMIN &&
		!cred->uid && !cred->euid && cap <= NS_CAP_LAST &&
		(cred->effective & NS_CAP_FULL) == NS_CAP_FULL &&
		(cred->effective & (1ULL << cap));
}

/* The same test for a task, for checks that hold the task and not a snapshot. */
static inline bool task_is_full_admin(const struct task *task, unsigned cap)
{
	if (!task)
		return false;
	task_ptrace_creds cred = {
		.uid = task->uid, .euid = task->euid,
		.effective = task->cap_effective, .role = task->aux_role,
		.valid = true,
	};
	return cred_is_full_admin(&cred, cap);
}

/*
 * Full root: real and effective uid 0, every capability and the admin role.
 * The root shells of console, ssh, adb root and su hold it. Such a caller
 * also needs cap itself, so a dropped capability refuses it. Callers use
 * this one test to let it past a role check, never the unit or its name.
 */
static inline bool cred_is_full_admin(const task_ptrace_creds *cred, unsigned cap)
{
	return cred && cred->valid && cred->role == AUX_ROLE_ADMIN &&
		!cred->uid && !cred->euid && cap <= NS_CAP_LAST &&
		(cred->effective & NS_CAP_FULL) == NS_CAP_FULL &&
		(cred->effective & (1ULL << cap));
}

static inline struct security_cred security_cred_read(const struct task *task)
{
	struct security_cred cred = {
		.security = task->cred_security,
		.uid = task->uid, .euid = task->euid, .suid = task->suid,
		.gid = task->gid, .egid = task->egid, .sgid = task->sgid,
		.permitted = task->cap_permitted, .effective = task->cap_effective,
		.inheritable = task->cap_inheritable, .bounding = task->cap_bounding,
		.ambient = task->cap_ambient, .securebits = task->securebits,
		.keep_caps = task->keep_caps, .no_new_privs = task->no_new_privs,
		.ngroups = task->ngroups,
	};
	for (unsigned i = 0; i < cred.ngroups; i++) cred.groups[i] = task->groups[i];
	return cred;
}

static inline void security_cred_install(struct task *task,
	const struct security_cred *cred)
{
	task->uid = cred->uid;
	task->euid = cred->euid;
	task->suid = cred->suid;
	task->gid = cred->gid;
	task->egid = cred->egid;
	task->sgid = cred->sgid;
	task->cap_permitted = cred->permitted;
	task->cap_effective = cred->effective;
	task->cap_inheritable = cred->inheritable;
	task->cap_bounding = cred->bounding;
	task->cap_ambient = cred->ambient;
	task->securebits = cred->securebits;
	task->keep_caps = cred->keep_caps;
	task->no_new_privs = cred->no_new_privs;
	task->ngroups = cred->ngroups;
	for (unsigned i = 0; i < cred->ngroups; i++) task->groups[i] = cred->groups[i];
}

extern int security_cred_duplicate(struct security_cred *next,
	const struct security_cred *old);
extern void security_cred_abort(struct security_cred *cred);
extern void security_cred_commit(struct task *task, struct security_cred *cred);

#ifdef __cplusplus
}
#endif
#endif
