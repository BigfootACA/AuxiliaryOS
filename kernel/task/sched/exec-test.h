/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SCHED_EXEC_TEST_H
#define KERNEL_TASK_SCHED_EXEC_TEST_H

#include<kernel/task/task.h>

/* Runs in an exec that has begun, before and after the other threads are marked, with no lock held. */
typedef void(*exec_test_hook)(task*self,bool marked,void*context);

extern void exec_test_set_hook(exec_test_hook hook,void*context);

#endif
