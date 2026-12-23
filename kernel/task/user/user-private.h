/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_USER_USER_PRIVATE_H
#define KERNEL_TASK_USER_USER_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<context.h>
#include"../task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "user: "
#include<kernel/task/elf_load.h>
#include<kernel/task/exec.h>
#include<platform.h>

typedef struct user_start_info{
	char path[FILE_PATH_MAX];
	char**argv;
	char**envp;
	task_environment*environ;
	char*format;
	void*context;
	void(*release_context)(void*);
	bool inherit_stdio;
	uint32_t file_flags;
	uint32_t format_flags;
	file*stdio[3];
	file*cwd;
	// load from this open file instead of opening path
	file*image_file;
	bool prepared;
	exec_image image;
}user_start_info;

extern void user_context_exec(cpu_context*ctx,uintn_t entry,uintn_t sp);
extern void user_context_set_fork_result(cpu_context*ctx);
extern void user_context_set_stack(cpu_context*ctx,uintn_t stack);
extern bool user_context_is_valid(const cpu_context*ctx);
extern void user_context_validate(task*t,cpu_context*ctx);
extern void user_start_info_free(user_start_info*info);
extern int user_task_entry(void*arg);

#endif
