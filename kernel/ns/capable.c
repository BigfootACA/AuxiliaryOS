/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/namespace.h>
#include<kernel/security/security.h>
#include"../task/task.h"

bool task_capable(const task*t,uint32_t cap){
	if(!t||cap>NS_CAP_LAST)return false;
	return security_capable(t,cap)==0;
}

bool ns_capable(const ns_common*ns,uint32_t cap){
	task*tsk=task_current();
	if(!tsk||!tsk->mm)return false;
	/* A namespace owned by another user namespace is not ours to judge. */
	if(ns&&ns->owner)return false;
	return task_capable(tsk,cap);
}
