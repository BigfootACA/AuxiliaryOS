/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SCHED_PAUSE_TEST_H
#define KERNEL_TASK_SCHED_PAUSE_TEST_H

#include<kernel/task/task.h>

/* Runs once child has stopped or continued, before its parent is told, with no lock held. */
typedef void(*pause_test_hook)(task*child,int code,void*context);

extern void pause_test_set_hook(pause_test_hook hook,void*context);

#endif
