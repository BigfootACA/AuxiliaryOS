/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_CORE_TRACE_H
#define KERNEL_CORE_TRACE_H
#include<stdbool.h>
#include<sys/types.h>

extern bool system_trace_active;
extern void system_trace_switch(unsigned cpu,pid_t prev,pid_t next);

static inline bool system_trace_enabled(void){
	return __atomic_load_n(&system_trace_active,__ATOMIC_RELAXED);
}
#endif
