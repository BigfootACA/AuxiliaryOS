/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <string.h>
#include <kernel/security/security.h>
#include <kernel/security/commoncap.h>
#include <kernel/task/exec.h>
#include <kernel/task/task-api.h>
#include <kernel/mm/vma.h>

static int cap_task_fix_setuid(struct security_cred *new,
	const struct security_cred *old)
{
	if (new->securebits & SECBIT_NO_SETUID_FIXUP) return 0;
	if ((!old->uid || !old->euid || !old->suid) && new->uid && new->euid && new->suid) {
		if (!new->keep_caps) new->permitted = new->effective = 0;
		new->ambient = 0;
	}
	if (new->euid && !old->euid) new->effective = 0;
	if (!new->euid && old->euid) new->effective = new->permitted;
	return 0;
}

static int cap_capset(struct security_cred *new, const struct security_cred *old)
{
	if (new->inheritable & ~(old->inheritable | old->bounding)) return EPERM;
	if (!(old->effective & (1ULL << NS_CAP_SETPCAP)) &&
		(new->inheritable & ~(old->inheritable | old->permitted))) return EPERM;
	if (new->permitted & ~old->permitted) return EPERM;
	if (new->effective & ~new->permitted) return EPERM;
	new->ambient &= new->permitted & new->inheritable;
	return 0;
}

static int cap_capget(const struct task *task, uint64_t *effective,
	uint64_t *permitted, uint64_t *inheritable)
{
	*effective = task->cap_effective;
	*permitted = task->cap_permitted;
	*inheritable = task->cap_inheritable;
	return 0;
}

static int cap_bprm_creds_from_file(struct security_cred *new,
	const struct security_cred *old, const struct exec_image *image)
{
	if (image->set_uid || image->set_gid) new->ambient = 0;
	if (!(new->securebits & SECBIT_NOROOT) && (!new->uid || !new->euid)) {
		new->permitted = new->bounding | new->inheritable | new->ambient;
		new->effective = !new->euid ? new->permitted : new->ambient;
	} else new->permitted = new->effective = new->ambient;
	if (new->no_new_privs) {
		new->permitted &= old->permitted;
		new->effective &= new->permitted;
	}
	new->ambient &= new->permitted & new->inheritable;
	new->securebits &= ~SECBIT_KEEP_CAPS;
	new->keep_caps = false;
	return 0;
}

static int cap_ptrace_access_check(const struct task *target, unsigned mode,
	const struct task_ptrace_creds *caller)
{
	if ((target->instance == caller->instance || target->tgid == caller->tgid) &&
		(!target->mm || target->mm->id == caller->mm_id)) return 0;
	if (caller->effective & (1ULL << NS_CAP_SYS_PTRACE)) return 0;
	uint64_t caps = mode == TASK_PTRACE_FSCREDS ? caller->effective : caller->permitted;
	return target->cap_permitted & ~caps ? EACCES : 0;
}

static const struct security_operations capability_ops = {
	.id = 100,
	.task_fix_setuid = cap_task_fix_setuid,
	.capget = cap_capget, .capset = cap_capset,
	.bprm_creds_from_file = cap_bprm_creds_from_file,
	.ptrace_access_check = cap_ptrace_access_check,
};
REGISTER_SECURITY_MODULE(capability, 0, &capability_ops, NULL);
