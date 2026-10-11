/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CORE_KEXEC_ARM64_H
#define KERNEL_CORE_KEXEC_ARM64_H

#include<kernel/core/kexec.h>

typedef struct kexec_arm64_handoff kexec_arm64_handoff;

/* Architecture component; the caller supplies task, CPU and device quiesce.
 * Prepare runs inside the plan's backend prepare callback. Release is valid
 * before commit only. No EFI/domain/driver pointers cross the MMU-off boundary. */
extern int kexec_arm64_prepare(kexec_plan*plan,kexec_arm64_handoff**out);
extern void kexec_arm64_release(kexec_arm64_handoff*handoff);
extern noreturn void kexec_arm64_enter(kexec_arm64_handoff*handoff);

#endif
