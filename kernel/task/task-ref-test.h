/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_TASK_TASK_REF_TEST_H
#define _KERNEL_TASK_TASK_REF_TEST_H

#include<kernel/task/task.h>

typedef void(*task_ref_test_hook)(task*,void*);

extern void task_ref_test_set_hook(task_ref_test_hook hook,void*context);
extern bool task_ref_test_lock_held(void);

#endif
