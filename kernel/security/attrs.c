/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/security/attrs.h>
#include <kernel/mm/memory.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>

const char *security_attr_name(unsigned attr)
{
	switch(attr){
	case LSM_ATTR_CURRENT:return "current";
	case LSM_ATTR_EXEC:return "exec";
	case LSM_ATTR_FSCREATE:return "fscreate";
	case LSM_ATTR_KEYCREATE:return "keycreate";
	case LSM_ATTR_PREV:return "prev";
	case LSM_ATTR_SOCKCREATE:return "sockcreate";
	default:return NULL;
	}
}

unsigned security_attr_id(const char *name)
{
	for(unsigned attr=LSM_ATTR_CURRENT;attr<=LSM_ATTR_SOCKCREATE;attr++)
		if(!strcmp(name,security_attr_name(attr)))return attr;
	return LSM_ATTR_UNDEF;
}

const struct security_module *security_module_named(const char *name)
{
	for(size_t i=0;i<security_module_count();i++){
		const struct security_module *module=security_module_at(i);
		if(!strcmp(name,module->name))return module;
	}
	return NULL;
}

int security_attr_get(struct task *task,uint64_t id,unsigned attr,
	void **value,size_t *size,uint64_t *flags)
{
	size_t capacity=*size;
	*value=NULL;*size=0;*flags=0;
	int error=EOPNOTSUPP;
	for(size_t i=0;i<security_module_count();i++){
		const struct security_module *module=security_module_at(i);
		if((id&&id!=module->ops->id)||!module->ops->getselfattr)continue;
		size_t length=0;
		uint64_t context_flags=0;
		sched_lock_acquire();
		error = security_audit_errno(module->ops->getselfattr(task, attr, NULL, &length, &context_flags));
		sched_lock_release();
		if (error)
			security_audit_hook("getselfattr", error);
		if(error==EOPNOTSUPP)continue;
		if(error!=E2BIG&&error)break;
		*size=length;
		if(length>capacity)return E2BIG;
		size_t allocated=length;
		void *buffer=length?malloc(length):NULL;
		if(length&&!buffer)return ENOMEM;
		sched_lock_acquire();
		error = security_audit_errno(module->ops->getselfattr(task, attr, buffer, &length, &context_flags));
		sched_lock_release();
		if (error)
			security_audit_hook("getselfattr", error);
		if(!error&&length>allocated)error=EOVERFLOW;
		if(!error){*value=buffer;*size=length;*flags=context_flags;return 0;}
		if(error==E2BIG)*size=length;
		free(buffer);
		break;
	}
	return error;
}

int security_attr_set(struct task *task,uint64_t id,unsigned attr,
	const void *value,size_t size,uint64_t flags)
{
	if(task!=task_current())return EACCES;
	if(size>PAGE_SIZE)return E2BIG;
	for(size_t i=0;i<security_module_count();i++){
		const struct security_module *module=security_module_at(i);
		if((id&&id!=module->ops->id)||!module->ops->setselfattr)continue;
		sched_lock_acquire();
		int error = security_audit_errno(module->ops->setselfattr(task, attr, value, size, flags));
		sched_lock_release();
		if (error)
			security_audit_hook("setselfattr", error);
		if(!id&&error==EOPNOTSUPP)continue;
		return error;
	}
	return EOPNOTSUPP;
}

int security_peer_get(struct socket *socket,void **value,size_t *size)
{
	size_t capacity=*size;
	*value=NULL;*size=0;
	int error=ENOPROTOOPT;
	for(size_t i=0;i<security_module_count();i++){
		const struct security_module *module=security_module_at(i);
		if(!module->ops->getpeersec)continue;
		size_t length=0;
		error = security_audit_errno(module->ops->getpeersec(socket, NULL, &length));
		if (error)
			security_audit_hook("getpeersec", error);
		if(error==EOPNOTSUPP||error==ENOPROTOOPT)continue;
		if(error!=E2BIG&&error)break;
		*size=length;
		if(length>capacity)return E2BIG;
		size_t allocated=length;
		void *buffer=length?malloc(length):NULL;
		if(length&&!buffer)return ENOMEM;
		error = security_audit_errno(module->ops->getpeersec(socket, buffer, &length));
		if (error)
			security_audit_hook("getpeersec", error);
		if(!error&&length>allocated)error=EOVERFLOW;
		if(!error){*value=buffer;*size=length;return 0;}
		if(error==E2BIG)*size=length;
		free(buffer);
		break;
	}
	return error;
}
