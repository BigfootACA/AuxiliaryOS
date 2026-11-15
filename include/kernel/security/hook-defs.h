/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intentionally included repeatedly with SECURITY_HOOK defined. */
#ifndef SECURITY_CAPABLE_HOOK
#define SECURITY_CAPABLE_HOOK SECURITY_HOOK
#define SECURITY_CAPABLE_LOCAL
#endif
SECURITY_CAPABLE_HOOK(int, capable, (const struct task *task, unsigned cap), (task, cap))
#ifdef SECURITY_CAPABLE_LOCAL
#undef SECURITY_CAPABLE_HOOK
#undef SECURITY_CAPABLE_LOCAL
#endif
SECURITY_HOOK(int, locked_down, (unsigned reason), (reason))
SECURITY_HOOK(int, task_fix_setuid, (struct security_cred *next, const struct security_cred *old), (next, old))
SECURITY_HOOK(int, capget, (const struct task *task, uint64_t *effective, uint64_t *permitted, uint64_t *inheritable), (task, effective, permitted, inheritable))
SECURITY_HOOK(int, capset, (struct security_cred *next, const struct security_cred *old), (next, old))
SECURITY_HOOK(int, bprm_creds_from_file, (struct security_cred *next, const struct security_cred *old, const struct exec_image *image), (next, old, image))
SECURITY_HOOK(int, ptrace_access_check, (const struct task *task, unsigned mode, const struct task_ptrace_creds *caller), (task, mode, caller))
SECURITY_HOOK(int, cred_alloc_blank, (struct security_cred *cred), (cred))
SECURITY_HOOK(void, cred_free, (struct security_cred *cred), (cred))
SECURITY_HOOK(int, cred_prepare, (struct security_cred *next, const struct security_cred *old), (next, old))
SECURITY_HOOK(int, task_alloc, (struct task *task, const struct task *parent), (task, parent))
SECURITY_HOOK(void, task_free, (struct task *task), (task))
SECURITY_HOOK(int, task_fix_setgid, (struct security_cred *next, const struct security_cred *old), (next, old))
SECURITY_HOOK(int, task_fix_setgroups, (struct security_cred *next, const struct security_cred *old), (next, old))
SECURITY_HOOK(int, task_setnice, (struct task *task, int nice), (task, nice))
SECURITY_HOOK(int, task_kill, (const struct task *sender, const struct task *target, int signal), (sender, target, signal))
SECURITY_HOOK(int, task_setpgid, (struct task *task, uint32_t pgid), (task, pgid))
SECURITY_HOOK(int, task_setscheduler, (struct task *task, unsigned policy), (task, policy))
SECURITY_HOOK(int, task_setrlimit, (struct task *task, unsigned resource, uint64_t soft, uint64_t hard), (task, resource, soft, hard))
SECURITY_HOOK(int, task_prlimit, (struct task *task, unsigned resource, bool write), (task, resource, write))
SECURITY_HOOK(int, task_prctl, (struct task *task, unsigned option, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4), (task, option, a1, a2, a3, a4))
SECURITY_HOOK(int, bprm_creds_for_exec, (struct task *task, const struct exec_image *image), (task, image))
SECURITY_HOOK(int, bprm_check_security, (struct task *task, const struct exec_image *image, const struct security_cred *cred), (task, image, cred))
SECURITY_HOOK(void, bprm_committing_creds, (struct task *task), (task))
SECURITY_HOOK(void, bprm_committed_creds, (struct task *task), (task))
SECURITY_HOOK(int, settime, (void), ())
SECURITY_HOOK(int, syslog, (unsigned action), (action))
SECURITY_HOOK(int, namespace_unshare, (uintptr_t flags), (flags))
SECURITY_HOOK(int, namespace_install, (unsigned type), (type))
SECURITY_HOOK(int, cgroup_attach, (struct task *task, const void *group), (task, group))
SECURITY_HOOK(int, task_movememory, (struct task *task), (task))
SECURITY_HOOK(int, mm_alloc, (struct mm_struct *mm), (mm))
SECURITY_HOOK(void, mm_free, (struct mm_struct *mm), (mm))
SECURITY_HOOK(int, mm_clone, (struct mm_struct *next, const struct mm_struct *old), (next, old))
