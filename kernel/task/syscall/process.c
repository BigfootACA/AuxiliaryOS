/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * System call dispatch
 *
 */

// esr.h before context.h: it is what gives cpu_context its decoded esr view
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#if defined(__arm__)||defined(__aarch64__)
#include<reference/esr.h>
#endif
#include<context.h>
#include"../task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "syscall: "
#include<stdio.h>
#include<platform.h>
#include<context.h>
// sections.h has to come first, initdata.h only defines INITDATA with it
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/elf_load.h>
#include<kernel/task/fd.h>
#include<kernel/task/perm.h>
#include<kernel/fs/filesystem.h>
#include<fcntl.h>
#include"../syscall_file/syscall-file-private.h"
#include<kernel/ns/pid.h>
#include<config.h>

// the address space of the calling task, NULL when it has none
static mm_struct*current_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

// ---------------------------------------------------------------- process

static intn_t sys_exit(uintn_t code,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	log_verbose("task exiting with code %d",(int)code);
	// never comes back, the task is off the run queue for good
	task_exit((int)code);
	return 0;
}

static intn_t sys_exit_group(
	uintn_t code,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	task_exit_group((int)code);
	return 0;
}

static intn_t sys_getpid(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=task_current();
	pid_namespace*ns;
	pid_t value;
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	ns=pid_ns_active_get(t);
	value=(pid_t)task_tgid_nr(t,ns);
	pid_ns_put(ns);
	return value;
}

static intn_t sys_gettid(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=task_current();
	pid_namespace*ns;
	pid_t value;
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	ns=pid_ns_active_get(t);
	value=(pid_t)task_pid_nr(t,ns);
	pid_ns_put(ns);
	return value;
}

static intn_t sys_getppid(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=task_current();
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	return t?(intn_t)t->ns_ppid:-ESRCH;
}

static intn_t sys_setpgid(uintn_t pid,uintn_t pgid,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*cur=task_current(),*target;
	bool held=false;
	pid_namespace*ns=NULL;
	int r=ESRCH;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!cur)return -ESRCH;
	ns=pid_ns_active_get(cur);
	if(!ns)return -ESRCH;
	if(pid==0)target=cur;
	else if(ns&&ns->level>0)target=task_find_ns_get(ns,(uint32_t)pid,false),held=true;
	else target=task_find_get((pid_t)pid),held=true;
	if(!target)goto out;
	if(pgid>0&&ns&&ns->level>0){
		task*group=task_find_ns_get(ns,(uint32_t)pgid,false);
		if(!group){
			r=ESRCH;
			goto out;
		}
		r=(int)group->pid;
		task_put(group);
	}else r=(int)pgid;
	r=task_set_pgid(target,(pid_t)r,pgid?(uint32_t)pgid:task_tgid_nr(target,ns));
out:
	pid_ns_put(ns);
	if(held)task_put(target);
	return r==0?0:-r;
}

static intn_t sys_getpgid(uintn_t pid,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*cur=task_current(),*target;
	bool held=false;
	pid_namespace*ns;
	pid_t value;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!cur)return -ESRCH;
	ns=pid_ns_active_get(cur);
	if(pid==0)target=cur;
	else if(ns&&ns->level>0)
		target=task_find_ns_get(ns,(uint32_t)pid,false),held=true;
	else target=task_find_get((pid_t)pid),held=true;
	if(!target){
		pid_ns_put(ns);
		return -ESRCH;
	}
	sched_lock_acquire();
	value=target->state==TASK_DEAD?-1:target->ns_pgid;
	sched_lock_release();
	if(held)task_put(target);
	pid_ns_put(ns);
	return value<0?-ESRCH:(intn_t)value;
}

static intn_t sys_getsid(uintn_t pid,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*cur=task_current(),*target;
	bool held=false;
	pid_namespace*ns;
	pid_t value;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!cur)return -ESRCH;
	ns=pid_ns_active_get(cur);
	if(pid==0)target=cur;
	else if(ns&&ns->level>0)
		target=task_find_ns_get(ns,(uint32_t)pid,false),held=true;
	else target=task_find_get((pid_t)pid),held=true;
	if(!target){
		pid_ns_put(ns);
		return -ESRCH;
	}
	sched_lock_acquire();
	value=target->state==TASK_DEAD?-1:target->ns_sid;
	sched_lock_release();
	if(held)task_put(target);
	pid_ns_put(ns);
	return value<0?-ESRCH:(intn_t)value;
}

static intn_t sys_setsid(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=task_current();
	int r;
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	r=task_set_sid(t);
	return r==0?(intn_t)t->ns_sid:-r;
}

static void free_strv(char**v){
	size_t i;
	if(!v)return;
	for(i=0;v[i];i++)free(v[i]);
	kvfree(v);
}

static int copy_strv(mm_struct*mm,uintn_t src,char***out){
	char**v,**grown;
	char*tmp;
	size_t i,total=sizeof(uintn_t),capacity=32;
	uintn_t p;
	int r;
	if(unlikely(!out))RET(EINVAL);
	*out=NULL;
	if(unlikely(!(v=kvzalloc(capacity*sizeof(*v)))))RET(ENOMEM);
	if(!src){
		*out=v;
		return 0;
	}
	if(unlikely(!(tmp=malloc(4096)))){
		kvfree(v);
		RET(ENOMEM);
	}
	// the pointers count as well, the last NULL among them, so empty strings come to an end too
	for(i=0;;i++){
		if(mm_copy_from_user(mm,&p,src+i*sizeof(p),sizeof(p))!=0){
			free(tmp),free_strv(v);
			RET(EFAULT);
		}
		if(!p)break;
		if((r=mm_copy_str_from_user(mm,tmp,p,4096))!=0){
			free(tmp),free_strv(v);
			RET(r==ENAMETOOLONG?E2BIG:EFAULT);
		}
		total+=sizeof(p)+strlen(tmp)+1;
		if(unlikely(total>EXEC_ARG_BYTES_MAX)){
			free(tmp),free_strv(v);
			RET(E2BIG);
		}
		if(i+1==capacity){
			if(unlikely(!(grown=kvzalloc(capacity*2*sizeof(*v))))){
				free(tmp),free_strv(v);
				RET(ENOMEM);
			}
			memcpy(grown,v,capacity*sizeof(*v));
			kvfree(v);
			v=grown,capacity*=2;
		}
		if(unlikely(!(v[i]=strdup(tmp)))){
			free(tmp),free_strv(v);
			RET(ENOMEM);
		}
	}
	free(tmp);
	*out=v;
	return 0;
}

static intn_t execve_name(const char *name, uintn_t argv, uintn_t envp,
	uint32_t file_flags, file **opened)
{
	int r;
	intn_t ret;
	char **av = NULL, **ev = NULL;
	mm_struct*mm=current_mm();
	if(!mm){
		r=EFAULT;
		goto done;
	}
	r = copy_strv(mm, argv, &av);
	if (r != 0)
		goto done;
	r = copy_strv(mm, envp, &ev);
	if (r != 0)
		goto done;
	if (unlikely(!av)) {
		r = ENOMEM;
		goto done;
	}
	if (!av[0]) {
		av[0] = strdup(name);
		if (unlikely(!av[0])) {
			r = ENOMEM;
			goto done;
		}
	}
	if (file_path_is_url(name)) {
		r = syscall_file_url_authorize(name);
		if (r != 0)
			goto done;
		file_flags |= FILE_URL;
	}
	if (opened && *opened) {
		file *input = *opened;
		*opened = NULL;
		ret = task_execve_file(input, name, av, ev, (uint32_t)file_flags);
	}
	else
		ret = task_execve(name, av, ev, (uint32_t)file_flags);
	free_strv(av);
	free_strv(ev);
	return ret;

done:
	if (opened && *opened) {
		file_unref(*opened);
		*opened = NULL;
	}
	free_strv(av);
	free_strv(ev);
	return -r;
}

static intn_t sys_execve(uintn_t path, uintn_t argv, uintn_t envp,
	uintn_t a3, uintn_t a4, uintn_t a5)
{
	char *name = NULL;
	intn_t ret;
	mm_struct *mm = current_mm();
	(void)a3;
	(void)a4;
	(void)a5;
	if (!mm)
		return -EFAULT;
	name = malloc(FILE_PATH_MAX);
	if (unlikely(!name))
		return -ENOMEM;
	if (mm_copy_str_from_user(mm, name, path, FILE_PATH_MAX) != 0) {
		free(name);
		return -EFAULT;
	}
	ret = execve_name(name, argv, envp, 0, NULL);
	free(name);
	return ret;
}

static intn_t sys_execveat(uintn_t dirfd, uintn_t path, uintn_t argv,
	uintn_t envp, uintn_t flags, uintn_t a5)
{
	file *fo = NULL;
	file *exec_file = NULL;
	char name[FILE_PATH_MAX];
	fs_driver *drv;
	int r;
	(void)a5;
	if (flags & ~(uintn_t)(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW))
		return -EINVAL;
	if (!path)
		return -EFAULT;
	r = syscall_file_path(dirfd, path, flags, &fo);
	if (r)
		return -r;
	if ((flags & AT_SYMLINK_NOFOLLOW) && fo->type == FILE_SYMLINK) {
		file_unref(fo);
		return -ELOOP;
	}
	if (file_permission(fo, PERM_EXEC | PERM_RUN)) {
		file_unref(fo);
		return -EACCES;
	}
	if (file_mount_flags(fo) & MS_NOEXEC) {
		file_unref(fo);
		return -EACCES;
	}
	if (fo->type == FILE_SYMLINK) {
		file_unref(fo);
		return -ELOOP;
	}
	if (fo->type != FILE_NORMAL) {
		file_unref(fo);
		return -EACCES;
	}
	drv = fo->fs ? fo->fs->drv : NULL;
	if (drv && drv->fs_open_file) {
		r = drv->fs_open_file(fo, &exec_file, FILE_ROX);
		if (r) {
			file_unref(fo);
			return -r;
		}
		if (exec_file == fo) {
			file_unref(exec_file);
			exec_file = NULL;
		} else if (exec_file)
			file_set_mount(exec_file, fo->mount);
	}
	if (!exec_file)
		exec_file = file_new_mount_view(fo, fo->mount);
	if (!exec_file) {
		file_unref(fo);
		return -ENOMEM;
	}
	exec_file->flags &= ~(FILE_ACCESS | FILE_PATH);
	exec_file->flags |= FILE_ROX;
	if (!file_get_path(exec_file, name, sizeof(name)))
		strlcpy(name, exec_file->name, sizeof(name));
	if (!name[0]) {
		file_unref(exec_file);
		file_unref(fo);
		return -ENOENT;
	}
	file_unref(fo);
	return execve_name(name, argv, envp, 0, &exec_file);
}

static intn_t sys_wait4(uintn_t pid,uintn_t status,uintn_t options,uintn_t usage,uintn_t a4,uintn_t a5){
	int st=0;
	intn_t r;
	mm_struct*mm=current_mm();
	(void)usage;(void)a4;(void)a5;
	options=(uint32_t)options;
	// WNOHANG, WUNTRACED, WCONTINUED, __WNOTHREAD, __WALL and __WCLONE
	if(options&~(uintn_t)(1|2|8|0x20000000|0x40000000|0x80000000))return -EINVAL;
	r=task_wait4((pid_t)(intn_t)pid,&st,(int)options);
	if(r==-EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
	if(r>0&&status&&(!mm||mm_copy_to_user(mm,status,&st,sizeof(st))!=0))return -EFAULT;
	return r;
}

static intn_t sys_sched_yield(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	task_yield();
	return 0;
}

static intn_t sys_clone(uintn_t flags,uintn_t stack,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a5;
	return task_clone(flags&~0xffU,stack,a2,a3,a4,flags&0xffU,0);
}

REGISTER_SYSCALL(exit,SYS_exit,"exit",sys_exit);
REGISTER_SYSCALL(exit_group,SYS_exit_group,"exit_group",sys_exit_group);
REGISTER_SYSCALL(getpid,SYS_getpid,"getpid",sys_getpid);
REGISTER_SYSCALL(getppid,SYS_getppid,"getppid",sys_getppid);
REGISTER_SYSCALL(gettid,SYS_gettid,"gettid",sys_gettid);
REGISTER_SYSCALL(setpgid,SYS_setpgid,"setpgid",sys_setpgid);
REGISTER_SYSCALL(getpgid,SYS_getpgid,"getpgid",sys_getpgid);
REGISTER_SYSCALL(getsid,SYS_getsid,"getsid",sys_getsid);
REGISTER_SYSCALL(setsid,SYS_setsid,"setsid",sys_setsid);
REGISTER_SYSCALL(sched_yield,SYS_sched_yield,"sched_yield",sys_sched_yield);
REGISTER_SYSCALL(clone,SYS_clone,"clone",sys_clone);
REGISTER_SYSCALL(execve,SYS_execve,"execve",sys_execve);
REGISTER_SYSCALL(execveat, SYS_execveat, "execveat", sys_execveat);
REGISTER_SYSCALL(wait4,SYS_wait4,"wait4",sys_wait4);
