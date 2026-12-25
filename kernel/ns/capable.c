/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/namespace.h>
#include<kernel/security/security.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/user.h>
#include"../task/task.h"

bool task_initial_user_ns(const task*t){
	nsproxy*proxy=task_nsproxy_get((task*)t);
	bool initial=proxy?proxy->ns[NS_USER]==ns_initial(NS_USER):!t->mm;
	nsproxy_put(proxy);
	return initial;
}

static bool task_capable_audited(const task*t,uint32_t cap,bool audit){
	if(!t||cap>NS_CAP_LAST)return false;
	return task_initial_user_ns(t)&&security_capable_audited(t,cap,audit)==0;
}

bool task_capable(const task*t,uint32_t cap){
	return task_capable_audited(t,cap,true);
}

bool task_capable_noaudit(const task*t,uint32_t cap){
	return task_capable_audited(t,cap,false);
}

bool perfmon_capable(void)
{
	task *tsk = task_current();

	return task_capable(tsk, NS_CAP_PERFMON) ||
		task_capable(tsk, NS_CAP_SYS_ADMIN);
}

bool ns_capable(const ns_common*ns,uint32_t cap){
	task*tsk=task_current();
	ns_common*current,*target;
	struct user_namespace*current_user;
	bool related=false,allowed=false;
	if(!tsk||!tsk->mm||cap>NS_CAP_LAST)return false;
	current_user=current_user_ns();
	current=current_user?ns_get(&current_user->ns):NULL;
	ns_put(current_user?&current_user->ns:NULL);
	if(!current)return false;
	target=ns&&ns->type&&ns->type->index==NS_USER?(ns_common*)ns:
		ns?ns->owner:ns_initial(NS_USER);
	if(!target)goto out;
	if(target==current){
		related=true;
	}else{
		/*
		 * The creator stamp is a one-time global uid/gid snapshot.  Do
		 * not infer ancestry from mutable namespace-visible credentials.
		 */
		for(ns_common*u=target;u&&u->type&&u->type->index==NS_USER;
			u=u->parent){
			struct user_namespace*child=container_of(u,struct user_namespace,ns);
			if(u->parent==current&&child->creator_stamped&&
				child->owner_uid==tsk->euid&&
				child->owner_gid==tsk->egid){
				related=true;
				break;
			}
		}
	}
	/* Check the capability only after target/current/creator relation. */
	allowed=related&&security_capable(tsk,cap)==0;
out:
	ns_put(current);
	return allowed;
}
