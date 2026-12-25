/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <kernel/security/attrs.h>
#include <kernel/security/subject.h>
#include <kernel/task/exec.h>
#include <kernel/fs/filesystem.h>
#include "mac-private.h"

static struct mac_cred *cred_blob(const struct security_cred *cred)
{
	return security_blob_get(cred->security,SECURITY_BLOB_CRED,&mac_operations);
}

int mac_cred_alloc_blank(struct security_cred *cred)
{
	struct mac_cred *blob=cred_blob(cred);
	if(blob)blob->sid=MAC_SID_KERNEL;
	return 0;
}

int mac_cred_prepare(struct security_cred *next,const struct security_cred *old)
{
	struct mac_cred *to=cred_blob(next),*from=cred_blob(old);
	if(to)*to=from?*from:(struct mac_cred){.sid=MAC_SID_KERNEL};
	return 0;
}

int mac_task_alloc(struct task *task,const struct task *parent)
{
	struct mac_cred *to=mac_task_cred(task),*from=mac_task_cred(parent);
	uint32_t sid=from?from->sid:MAC_SID_KERNEL;
	int error=mac_check(sid,sid,"process","fork");
	if(!error&&to)*to=from?*from:(struct mac_cred){.sid=MAC_SID_KERNEL};
	return error;
}

void mac_task_kernel(struct task *task)
{
	struct mac_cred *cred=mac_task_cred(task);
	if(cred)*cred=(struct mac_cred){.sid=MAC_SID_KERNEL};
}

static int process_check(const struct task *target,const char *permission)
{
	return mac_check(mac_task_sid(task_current()),mac_task_sid(target),"process",permission);
}

int mac_task_kill(const struct task *sender,const struct task *target,int signal)
{
	(void)signal;return mac_check(mac_task_sid(sender),mac_task_sid(target),"process","signal");
}
int mac_task_getattr(const struct task *target)
{
	return process_check(target,"getattr");
}
int mac_ptrace_access_check(const struct task *target,unsigned mode,const struct task_ptrace_creds *caller)
{
	uint32_t sid=caller?security_identity_value(&caller->security,&mac_operations):MAC_SID_UNLABELED;
	return (mode&TASK_PTRACE_NOAUDIT?mac_check_noaudit:mac_check)(
		sid?:MAC_SID_UNLABELED,mac_task_sid(target),"process","ptrace");
}
int mac_task_setnice(struct task *task,int nice) { (void)nice;return process_check(task,"setsched"); }
int mac_task_setpgid(struct task *task,uint32_t pgid) { (void)pgid;return process_check(task,"setsched"); }
int mac_task_setscheduler(struct task *task,unsigned policy) { (void)policy;return process_check(task,"setsched"); }
int mac_task_setrlimit(struct task *task,unsigned resource,uint64_t soft,uint64_t hard)
{
	(void)resource;(void)soft;(void)hard;return process_check(task,"setrlimit");
}
int mac_task_prlimit(struct task *task,unsigned resource,bool write)
{
	(void)resource;return process_check(task,write?"setrlimit":"getattr");
}
int mac_task_prctl(struct task *task,unsigned option,uintptr_t a1,uintptr_t a2,uintptr_t a3,uintptr_t a4)
{
	(void)option;(void)a1;(void)a2;(void)a3;(void)a4;return process_check(task,"setattr");
}

static int cred_check(const struct security_cred *old,const char *permission)
{
	struct mac_cred *blob=cred_blob(old);
	uint32_t sid=blob?blob->sid:MAC_SID_KERNEL;
	return mac_check(sid,sid,"process",permission);
}
int mac_task_fix_setuid(struct security_cred *next,const struct security_cred *old) { (void)next;return cred_check(old,"setuid"); }
int mac_task_fix_setgid(struct security_cred *next,const struct security_cred *old) { (void)next;return cred_check(old,"setgid"); }
int mac_task_fix_setgroups(struct security_cred *next,const struct security_cred *old) { (void)next;return cred_check(old,"setgroups"); }
int mac_capset(struct security_cred *next,const struct security_cred *old) { (void)next;return cred_check(old,"setcap"); }
int mac_capget(const struct task *task,uint64_t *effective,uint64_t *permitted,uint64_t *inheritable)
{
	(void)effective;(void)permitted;(void)inheritable;return process_check(task,"getattr");
}

static int exec_transition(const struct security_cred *old,const struct exec_image *image,uint32_t *target,bool *secure)
{
	struct mac_cred *from=cred_blob(old);
	uint32_t source=from?from->sid:MAC_SID_KERNEL;
	uint32_t executable=security_identity_value(&image->executable,&mac_operations),sid=source;
	uint64_t generation=mac_active_generation();
	*target=source;*secure=false;
	if(!generation)return 0;
	if(!executable){
		if(from&&from->exec)return EACCES;
		return mac_check(source,source,"process","execmem");
	}
	int error=mac_check(source,executable,"file","execute");
	if(error)return error;
	if(from&&from->exec)sid=from->exec;
	else {
		error=mac_transition(2,source,executable,NULL,NULL,&sid);
		if(error==ENOENT){sid=source;error=0;}
		if(error)return error;
	}
	if(sid!=source){
		error=mac_check(source,sid,"process","transition");
		if(!error)error=mac_check(sid,executable,"file","entrypoint");
		if(!error&&old->no_new_privs)error=mac_check(source,sid,"process","nnp_transition");
	}else error=mac_check(source,executable,"file","execute_no_trans");
	if(error)return error;
	*target=sid;
	*secure=sid!=source&&!mac_allowed(source,sid,"process","noatsecure");
	return generation==mac_active_generation()?0:EAGAIN;
}

int mac_bprm_prepare_image(struct exec_image *image,struct file *file)
{
	uint32_t executable,sid;
	int error=mac_file_sid(file,&executable);
	if(error)return error;
	security_identity_set(&image->executable,&mac_operations,executable);
	struct task *task=task_current();
	struct security_cred old=task?security_cred_read(task):(struct security_cred){0};
	bool secure;
	error=exec_transition(&old,image,&sid,&secure);
	if(!error){
		struct mac_cred *from=cred_blob(&old);
		image->secureexec|=secure;
		image->nondumpable|=sid!=(from?from->sid:MAC_SID_KERNEL);
	}
	return error;
}

int mac_bprm_creds_from_file(struct security_cred *next,const struct security_cred *old,const struct exec_image *image)
{
	struct mac_cred *from=cred_blob(old),*to=cred_blob(next);
	if(!to)return EINVAL;
	uint32_t source=from?from->sid:MAC_SID_KERNEL,sid;
	bool secure;
	int error=exec_transition(old,image,&sid,&secure);
	if(error)return error;
	/* A changed decision must not install credentials on an unsafe stack. */
	if((secure&&!image->secureexec)||(sid!=source&&!image->nondumpable))return EAGAIN;
	to->previous=source;to->sid=sid;to->exec=0;to->fscreate=0;to->sockcreate=0;
	return 0;
}

int mac_getselfattr(const struct task *task,unsigned attr,void *value,size_t *size,uint64_t *flags)
{
	struct mac_cred *cred=mac_task_cred(task);
	uint32_t sid=0;
	if(attr==LSM_ATTR_CURRENT)sid=mac_task_sid(task);
	else if(attr==LSM_ATTR_PREV)sid=cred?cred->previous:0;
	else if(attr==LSM_ATTR_EXEC)sid=cred?cred->exec:0;
	else if(attr==LSM_ATTR_FSCREATE)sid=cred?cred->fscreate:0;
	else if(attr==LSM_ATTR_SOCKCREATE)sid=cred?cred->sockcreate:0;
	else return EOPNOTSUPP;
	*flags=0;
	if(!sid){
		size_t capacity=*size;*size=1;
		if(!capacity)return E2BIG;
		*(char*)value=0;return 0;
	}
	return mac_sid_to_context(sid,value,size);
}

int mac_setselfattr(struct task *task,unsigned attr,const void *value,size_t size,uint64_t flags)
{
	if(flags||!value||!size||size>MAC_CONTEXT_MAX)return EINVAL;
	const char *input=value;
	size_t length=size;
	if(!input[length-1])length--;
	if(length&&input[length-1]=='\n')length--;
	if(length>=MAC_CONTEXT_MAX||memchr(input,0,length))return EINVAL;
	char context[MAC_CONTEXT_MAX];memcpy(context,input,length);context[length]=0;
	struct mac_cred *cred=mac_task_cred(task);
	if(!cred)return EINVAL;
	uint32_t sid=0;
	const char *permission;
	uint32_t *slot;
	if(attr==LSM_ATTR_CURRENT){if(!length)return EINVAL;permission="dyntransition";slot=&cred->sid;}
	else if(attr==LSM_ATTR_EXEC){permission="setexec";slot=&cred->exec;}
	else if(attr==LSM_ATTR_FSCREATE){permission="setfscreate";slot=&cred->fscreate;}
	else if(attr==LSM_ATTR_SOCKCREATE){permission="setsockcreate";slot=&cred->sockcreate;}
	else return EOPNOTSUPP;
	int error=attr==LSM_ATTR_CURRENT?mac_check_context(cred->sid,context,"process",permission):
		mac_check(cred->sid,cred->sid,"process",permission);
	if(!error&&attr==LSM_ATTR_EXEC&&length)error=mac_check_context(cred->sid,context,"process","transition");
	if(!error&&length)error=mac_context_to_sid(context,&sid);
	if(!error){if(attr==LSM_ATTR_CURRENT)cred->previous=cred->sid;*slot=sid;}
	return error;
}

int mac_task_set_new_exec(struct task *task,const char *context)
{
	sched_lock_acquire();
	int error=EACCES;
	if(task&&task->state==TASK_NEW&&mac_task_sid(task_current())==MAC_SID_KERNEL&&
		mac_task_sid(task)==MAC_SID_KERNEL)
		error=mac_setselfattr(task,LSM_ATTR_EXEC,context,strlen(context)+1,0);
	sched_lock_release();
	return error;
}
