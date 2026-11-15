/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/security/attrs.h>
#include <kernel/task/task.h>
#include <kernel/task/syscall.h>
#include <kernel/mm/vma.h>

static intn_t sys_lsm_list_modules(uintn_t ids,uintn_t usize,uintn_t flags,
	uintn_t unused3,uintn_t unused4,uintn_t unused5)
{
	(void)unused3;(void)unused4;(void)unused5;
	if((uint32_t)flags)return -EINVAL;
	struct task *task=task_current();
	struct mm_struct *mm=task?task->mm:NULL;
	uint32_t capacity,required=security_module_count()*sizeof(uint64_t);
	if(!mm||mm_copy_from_user(mm,&capacity,usize,sizeof(capacity)))return -EFAULT;
	if(mm_copy_to_user(mm,usize,&required,sizeof(required)))return -EFAULT;
	if(capacity<required)return -E2BIG;
	for(size_t i=0;i<security_module_count();i++){
		uint64_t id=security_module_at(i)->ops->id;
		if(ids>UINTN_MAX-i*sizeof(id)||mm_copy_to_user(mm,ids+i*sizeof(id),&id,sizeof(id)))return -EFAULT;
	}
	return security_module_count();
}

static intn_t sys_lsm_get_self_attr(uintn_t attr,uintn_t uctx,uintn_t usize,
	uintn_t flags,uintn_t unused4,uintn_t unused5)
{
	(void)unused4;(void)unused5;
	attr=(uint32_t)attr;flags=(uint32_t)flags;
	if(!attr||!usize)return -EINVAL;
	struct task *task=task_current();
	struct mm_struct *mm=task?task->mm:NULL;
	uint32_t capacity;
	if(!mm||mm_copy_from_user(mm,&capacity,usize,sizeof(capacity)))return -EFAULT;
	uint64_t selected=0;
	if(flags){
		if(flags!=LSM_FLAG_SINGLE||!uctx)return -EINVAL;
		struct lsm_ctx header;
		if(mm_copy_from_user(mm,&header,uctx,sizeof(header)))return -EFAULT;
		if(!(selected=header.id))return -EINVAL;
	}
	uint32_t total=0;
	unsigned count=0;
	bool toobig=false;
	for(size_t i=0;i<security_module_count();i++){
		uint64_t id=security_module_at(i)->ops->id;
		if(selected&&selected!=id)continue;
		void *value;
		size_t remaining=total<capacity?capacity-total:0;
		size_t length=remaining>sizeof(struct lsm_ctx)?remaining-sizeof(struct lsm_ctx):0;
		uint64_t context_flags;
		int error=security_attr_get(task,id,attr,&value,&length,&context_flags);
		if(error==EOPNOTSUPP)continue;
		if(error&&error!=E2BIG)return -error;
		if(length>UINT32_MAX-sizeof(struct lsm_ctx)-(sizeof(void*)-1)){
			free(value);return -EOVERFLOW;
		}
		size_t entrysize=(sizeof(struct lsm_ctx)+length+sizeof(void*)-1)&~(sizeof(void*)-1);
		if(entrysize>UINT32_MAX-total){free(value);return -EOVERFLOW;}
		struct lsm_ctx header={.id=id,.flags=context_flags,
			.len=entrysize,.ctx_len=length};
		uint32_t needed=(uint32_t)header.len;
		if(error==E2BIG||total>capacity||needed>capacity-total)toobig=true;
		error=0;
		if(!toobig&&uctx){
			uint64_t padding=0;
			size_t pad=entrysize-sizeof(header)-length;
			if(uctx>UINTN_MAX-total-needed||
				mm_copy_to_user(mm,uctx+total,&header,sizeof(header))||
				mm_copy_to_user(mm,uctx+total+sizeof(header),value,length)||
				(pad&&mm_copy_to_user(mm,uctx+total+sizeof(header)+length,&padding,pad)))error=EFAULT;
		}
		free(value);
		if(error)return -error;
		total+=needed;
		count++;
		if(selected)break;
	}
	if(mm_copy_to_user(mm,usize,&total,sizeof(total)))return -EFAULT;
	if(toobig)return -E2BIG;
	return count?(intn_t)count:-EOPNOTSUPP;
}

static intn_t sys_lsm_set_self_attr(uintn_t attr,uintn_t uctx,uintn_t size,
	uintn_t flags,uintn_t unused4,uintn_t unused5)
{
	(void)unused4;(void)unused5;
	attr=(uint32_t)attr;flags=(uint32_t)flags;size=(uint32_t)size;
	if(flags||size<sizeof(struct lsm_ctx))return -EINVAL;
	if(size>PAGE_SIZE)return -E2BIG;
	struct task *task=task_current();
	struct mm_struct *mm=task?task->mm:NULL;
	struct lsm_ctx *context=malloc(size);
	if(!context)return -ENOMEM;
	int error=0;
	if(!mm||mm_copy_from_user(mm,context,uctx,size))error=EFAULT;
	else if(context->len>size||context->ctx_len>context->len||
		context->len-context->ctx_len<sizeof(*context))error=EINVAL;
	else if(!context->id)error=EOPNOTSUPP;
	else error=security_attr_set(task,context->id,attr,context->ctx,context->ctx_len,context->flags);
	free(context);
	return -error;
}

REGISTER_SYSCALL(lsm_get_self_attr,SYS_lsm_get_self_attr,"lsm_get_self_attr",sys_lsm_get_self_attr);
REGISTER_SYSCALL(lsm_set_self_attr,SYS_lsm_set_self_attr,"lsm_set_self_attr",sys_lsm_set_self_attr);
REGISTER_SYSCALL(lsm_list_modules,SYS_lsm_list_modules,"lsm_list_modules",sys_lsm_list_modules);
