// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * The initial identity is present while mapped credentials are staged.
 */
#include<defines.h>
#include<errno.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/user.h>
#include"../task/task.h"

static struct user_namespace user_initial = {
	.ns = {.state = NS_LIVE, .refs = 1},
};

static namespace_type namespace_type_user = {
	.name = "user",
	.clone_flag = CLONE_NEWUSER,
	.index = NS_USER,
	.enabled = false,
	.initial = &user_initial.ns,
};
REGISTER_NAMESPACE(user);

int userns_stamp_creator(struct user_namespace*child,task*creator){
	struct user_namespace*parent;
	if(!child||!creator||creator!=task_current())return EINVAL;
	if(child->creator_stamped)return EBUSY;
	if(!(parent=current_user_ns()))return EPERM;
	if(child->ns.parent!=&parent->ns){
		ns_put(&parent->ns);
		return EPERM;
	}
	/* owner_uid/owner_gid are the creation-time global credential stamp. */
	child->owner_uid=creator->euid;
	child->owner_gid=creator->egid;
	child->creator_stamped=true;
	ns_put(&parent->ns);
	return 0;
}

struct user_namespace*current_user_ns(void){
	task*tsk=task_current();
	nsproxy*proxy;
	ns_common*common;
	if(!tsk||!(proxy=task_nsproxy_get(tsk)))return NULL;
	common=proxy->ns[NS_USER]?ns_get(proxy->ns[NS_USER]):NULL;
	nsproxy_put(proxy);
	return common?container_of(common,struct user_namespace,ns):NULL;
}
