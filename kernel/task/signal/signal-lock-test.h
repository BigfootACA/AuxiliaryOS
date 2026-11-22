/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_TASK_SIGNAL_SIGNAL_LOCK_TEST_H
#define _KERNEL_TASK_SIGNAL_SIGNAL_LOCK_TEST_H

#include<kernel/task/signal.h>

typedef void(*signal_lock_test_hook)(struct task*,signal_state*,void*);

extern void signal_lock_test_set_hook(signal_lock_test_hook hook,void*context);
extern void signal_lock_test_notify(struct task*t,signal_state*s);

#endif
