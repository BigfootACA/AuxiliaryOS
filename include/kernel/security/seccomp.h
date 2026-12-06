/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_SECCOMP_H
#define _KERNEL_SECURITY_SECCOMP_H
#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/task/task.h>
#include<kernel/task/context.h>

struct seccomp_filter;
extern int seccomp_install(task*t,uintn_t program);
extern struct seccomp_filter*seccomp_filter_get(struct seccomp_filter*filter);
extern void seccomp_filter_put(struct seccomp_filter*filter);
extern unsigned seccomp_filter_count(const task*t);
extern bool seccomp_reject(task*t,cpu_context*ctx,bool binding_syscall);
#endif
