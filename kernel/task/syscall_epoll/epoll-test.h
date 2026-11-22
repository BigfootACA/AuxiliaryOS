/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_TASK_SYSCALL_EPOLL_EPOLL_TEST_H
#define _KERNEL_TASK_SYSCALL_EPOLL_EPOLL_TEST_H

#include<stdint.h>
#include<kernel/task/signal.h>

extern void epoll_test_store_mask(signal_state*signals,uint64_t mask,uint64_t*saved);

#endif
