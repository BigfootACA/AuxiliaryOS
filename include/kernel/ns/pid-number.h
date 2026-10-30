/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_NS_PID_NUMBER_H
#define _KERNEL_NS_PID_NUMBER_H
#include<stdint.h>
#define PID_NS_MAX 32
struct ns_common;
typedef struct task_pid_number{
	struct ns_common*ns;
	uint32_t nr;
}task_pid_number;
#endif
