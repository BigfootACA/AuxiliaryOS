/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intentionally included repeatedly with SECURITY_HOOK defined. */
SECURITY_HOOK(capable, (const struct task *task, unsigned cap), (task, cap))
SECURITY_HOOK(locked_down, (unsigned reason), (reason))
