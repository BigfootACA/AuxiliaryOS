/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Starting a user process
 *
 * A user task is an ordinary kernel task that happens to own an address
 * space and, once its kernel side has finished setting up, drops to EL0 and
 * never comes back. Everything after that point reaches the kernel through
 * the exception path.
 *
 */

#include"task.h"
// task.h sets the shared "task" tag, this file logs about user processes
#undef LOG_PREFIX
#define LOG_PREFIX "user: "
#include<kernel/elf_load.h>
#include<platform.h>

typedef struct user_start_info{
	char path[FILE_PATH_MAX];
}user_start_info;

/*
 * Body of a user task, still running in the kernel. It builds the address
 * space, loads the image, and then leaves for EL0.
 */
static int user_task_entry(void*arg){
	int r;
	uintn_t entry=0,sp=0;
	mm_struct*mm=NULL;
	task*t=task_current();
	user_start_info*info=arg;
	if(unlikely(!t||!info)){
		free(info);
		return -EINVAL;
	}
	if(unlikely(!(mm=mm_new()))){
		log_error("cannot create an address space: %s",strerr);
		free(info);
		return -ENOMEM;
	}
	if(unlikely((r=elf_load_path(info->path,mm,&entry))!=0)){
		log_error("cannot load %s: %s",info->path,strerror(r));
		goto fail;
	}
	if(unlikely((r=elf_setup_stack(mm,&sp))!=0)){
		log_error("cannot place the user stack: %s",strerror(r));
		goto fail;
	}
	t->mm=mm;
	t->user_entry=entry;
	t->user_stack=sp;
	t->scope=TASK_USER;
	log_info(
		"%s entry 0x%"FMT_HN" stack 0x%"FMT_HN,
		info->path,entry,sp
	);
	mm_dump(mm);
	free(info);
	/*
	 * Install the address space on this cpu before leaving. The scheduler
	 * does this on every switch, but nothing has switched since t->mm was
	 * set, so the first entry has to do it itself.
	 */
	mm_activate(mm);
	arch_enter_user(entry,sp);
	fail:
	mm_unref(mm);
	free(info);
	return r;
}

task*user_task_create(const char*name,const char*path){
	task*t;
	user_start_info*info;
	if(unlikely(!path))EPRET(EINVAL);
	if(unlikely(!(info=zalloc(sizeof(user_start_info)))))EPRET(ENOMEM);
	strlcpy(info->path,path,sizeof(info->path));
	if(unlikely(!(t=task_create_kernel(name?:"user",user_task_entry,info)))){
		free(info);
		return NULL;
	}
	return t;
}

int user_task_run(const char*name,const char*path){
	int r;
	task*t;
	if(unlikely(!(t=user_task_create(name,path))))RET(errno?:ENOMEM);
	if(unlikely((r=task_start(t))!=0))RET(r);
	return 0;
}
