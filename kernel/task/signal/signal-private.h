/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SIGNAL_SIGNAL_PRIVATE_H
#define KERNEL_TASK_SIGNAL_SIGNAL_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#if defined(__arm__)||defined(__aarch64__)
#include<reference/esr.h>
#endif
#include<context.h>
#include"../task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "signal: "
#include<stdio.h>
#include<platform.h>
#include<kernel/task/signal.h>

#define SIGPAGE_ADDR (VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE-PAGE_SIZE)

extern noreturn void signal_terminate(int sig);

#endif
