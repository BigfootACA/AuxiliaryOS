/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_TASK_ROLE_H
#define AUX_TASK_ROLE_H

#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>

enum task_role{
	TASK_ROLE_NONE,
	TASK_ROLE_SERVICE,
	TASK_ROLE_ADMIN,
	TASK_ROLE_MANAGER,
	TASK_ROLE_ACCESSIBILITY,
};

extern int task_role(pid_t pid);
extern int task_role_unit(pid_t pid,char*buffer,size_t size);
extern int task_lookup_path(pid_t pid,char*buffer,size_t size);
extern int task_lookup_path_bus(int bus,pid_t pid,char*buffer,size_t size);
/* When pid started, which tells it from a later process of the same number. */
extern int task_lookup_start_bus(int bus,pid_t pid,uint64_t*start_ns);

#endif
