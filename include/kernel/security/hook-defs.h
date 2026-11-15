/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intentionally included repeatedly with SECURITY_HOOK defined. */
#ifndef SECURITY_CAPABLE_HOOK
#define SECURITY_CAPABLE_HOOK SECURITY_HOOK
#define SECURITY_CAPABLE_LOCAL
#endif
SECURITY_CAPABLE_HOOK(capable, (const struct task *task, unsigned cap), (task, cap))
#ifdef SECURITY_CAPABLE_LOCAL
#undef SECURITY_CAPABLE_HOOK
#undef SECURITY_CAPABLE_LOCAL
#endif
SECURITY_HOOK(locked_down, (unsigned reason), (reason))
SECURITY_HOOK(task_fix_setuid, (struct security_cred *new, const struct security_cred *old), (new, old))
SECURITY_HOOK(capget, (const struct task *task, uint64_t *effective, uint64_t *permitted, uint64_t *inheritable), (task, effective, permitted, inheritable))
SECURITY_HOOK(capset, (struct security_cred *new, const struct security_cred *old), (new, old))
SECURITY_HOOK(bprm_creds_from_file, (struct security_cred *new, const struct security_cred *old, const struct exec_image *image), (new, old, image))
SECURITY_HOOK(ptrace_access_check, (const struct task *task, unsigned mode, const struct task_ptrace_creds *caller), (task, mode, caller))
