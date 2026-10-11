/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_HANDOFF_USER_PROBE_H
#define KERNEL_TESTS_HANDOFF_USER_PROBE_H

#define HANDOFF_PROBE_SYS_EXIT 93

#ifndef _ASM_FILE
#include<defines.h>
#include<stdint.h>
#include<kernel/task/syscall.h>

static_assert(HANDOFF_PROBE_SYS_EXIT==SYS_exit,"user spinner uses the real Linux ARM64 exit ABI");
extern const uint8_t handoff_user_probe_start[],handoff_user_probe_end[];
#endif
#endif
