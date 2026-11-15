/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_COMMONCAP_H
#define _KERNEL_SECURITY_COMMONCAP_H

#include <errno.h>
#include <kernel/ns/capable.h>
#include <kernel/task/task.h>
#include <kernel/task/ptrace.h>

struct security_cred {
	uint32_t uid, euid, suid, gid, egid, sgid;
	uint64_t permitted, effective, inheritable, bounding, ambient;
	uint32_t securebits;
	bool keep_caps, no_new_privs;
};

static inline int cap_capable(const struct task *task, unsigned cap)
{
	return !task || cap > NS_CAP_LAST ||
		!(task->cap_effective & (1ULL << cap)) ? EPERM : 0;
}

static inline struct security_cred security_cred_read(const struct task *task)
{
	return (struct security_cred) {
		.uid = task->uid, .euid = task->euid, .suid = task->suid,
		.gid = task->gid, .egid = task->egid, .sgid = task->sgid,
		.permitted = task->cap_permitted, .effective = task->cap_effective,
		.inheritable = task->cap_inheritable, .bounding = task->cap_bounding,
		.ambient = task->cap_ambient, .securebits = task->securebits,
		.keep_caps = task->keep_caps, .no_new_privs = task->no_new_privs,
	};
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
}

#endif
