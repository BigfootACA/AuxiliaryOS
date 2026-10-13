/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_TESTS_TASK_TASK_SELFTEST_PRIVATE_H
#define _KERNEL_TESTS_TASK_TASK_SELFTEST_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/task/task.h>

extern int task_passed;
extern int task_failed;
extern void task_check(bool ok,const char*what);
#define passed task_passed
#define failed task_failed
#define check task_check
extern int worker_yield(void*arg);
extern int read_counter(void);
extern bool wait_task_gone(pid_t pid,uint64_t timeout_ms);

#endif
