/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SCHED_AUTOREAP_TEST_H
#define KERNEL_TASK_SCHED_AUTOREAP_TEST_H

#include<kernel/task/task.h>

/* Runs in a task that ends, once it knows what process parent does with its children, with no lock held. */
typedef void(*autoreap_test_hook)(task*self,pid_t parent,void*context);

extern void autoreap_test_set_hook(autoreap_test_hook hook,void*context);

#endif
