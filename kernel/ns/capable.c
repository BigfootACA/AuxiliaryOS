/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/namespace.h>
#include"../task/task.h"

bool ns_capable(const ns_common*ns,uint32_t cap){
	task*tsk=task_current();
	if(!tsk||!tsk->mm||cap!=NS_CAP_SYS_ADMIN)return false;
	/* Root in the initial user namespace is the model's cap holder. */
	if(ns&&ns->owner)return false;
	return !tsk->euid;
}
