/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<limits.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<context.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>

int exec_task_adopt(task*owner,exec_image*image){
	int r;
	if(!owner||!image)return EINVAL;
	if(!image->binding)return 0;
	if(owner->exec_binding)return EBUSY;
	if(!image->binding->ops||!image->binding->ops->release)return EINVAL;
	if(image->binding->ops->attach&&(r=image->binding->ops->attach(image->binding,owner)))return r;
	owner->exec_binding=image->binding;
	image->binding=NULL;
	return 0;
}

void exec_task_release(task*owner){
	exec_binding*binding;
	if(!owner||(binding=owner->exec_binding)==NULL)return;
	owner->exec_binding=NULL;
	binding->ops->release(binding,owner);
}

bool exec_task_owns_syscall(const task*owner,const cpu_context*context){
	const exec_binding*binding=owner?owner->exec_binding:NULL;
	if(!binding)return false;
	if(binding->ops->owns_syscall)return binding->ops->owns_syscall(binding,owner,context);
	return binding->ops->syscall||binding->ops->fast_trap;
}

bool exec_task_syscall(task*owner,cpu_context*context){
	exec_binding*binding=owner?owner->exec_binding:NULL;
	if(binding&&binding->ops->syscall)return binding->ops->syscall(binding,owner,context);
	return false;
}

bool exec_task_fault(task*owner,cpu_context*context){
	exec_binding*binding=owner?owner->exec_binding:NULL;
	if(binding&&binding->ops->fault)return binding->ops->fault(binding,owner,context);
	return false;
}

exec_fast_result exec_task_fast_trap(task*owner,cpu_context*context){
	exec_binding*binding=owner?owner->exec_binding:NULL;
	if(binding&&binding->ops->fast_trap)return binding->ops->fast_trap(binding,owner,context);
	return EXEC_FAST_NONE;
}

bool exec_task_memory_fault(task*owner,cpu_context*context){
	exec_binding*binding=owner?owner->exec_binding:NULL;
	if(binding&&binding->ops->memory_fault)return binding->ops->memory_fault(binding,owner,context);
	return false;
}

bool exec_task_memory_delegated(task*owner){
	exec_binding*binding=owner?owner->exec_binding:NULL;
	return binding&&binding->ops->memory_access;
}

int exec_task_memory_access(task*owner,struct mm_struct*mm,const exec_memory_access*access){
	exec_binding*binding=owner?owner->exec_binding:NULL;
	if(binding&&binding->ops->memory_access)return binding->ops->memory_access(binding,owner,mm,access);
	return ENOSYS;
}

void exec_task_resume(task*owner,cpu_context*context){
	sched_handoff_checkpoint();
	exec_binding*binding=owner?owner->exec_binding:NULL;
	if(binding&&binding->ops->resume)binding->ops->resume(binding,owner,context);
}

void exec_task_resume_retry(task*owner,cpu_context*context){
	sched_handoff_checkpoint();
	exec_binding*binding=owner?owner->exec_binding:NULL;
	if(!binding)return;
	if(binding->ops->resume_retry)binding->ops->resume_retry(binding,owner,context);
	else if(binding->ops->resume)binding->ops->resume(binding,owner,context);
}
