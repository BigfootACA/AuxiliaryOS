/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CORE_SYSRQ_H
#define _KERNEL_CORE_SYSRQ_H

#include<defines.h>
#include<stdint.h>

/* Validate a single key before dispatch; unknown keys are EOPNOTSUPP. */
extern int kern_sysrq_validate(char key);
extern int kern_sysrq_invoke(char key);
/* Linux /proc/sysrq-trigger parser: first key, or every key after '_'. */
extern int kern_sysrq_proc_write(const void*data,size_t count,size_t*done);

typedef int(*kern_sysrq_test_fn)(char key,void*priv);
extern void kern_sysrq_test_override(kern_sysrq_test_fn fn,void*priv);

#endif
