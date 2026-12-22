// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * The initial identity is present while mapped credentials are staged.
 */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/user.h>
#include"../task/task.h"

static struct user_namespace user_initial = {
	.ns = {.state = NS_LIVE, .refs = 1},
};

static int user_create(ns_common*parent,ns_common**out){
	struct user_namespace*source=parent?
		container_of(parent,struct user_namespace,ns):&user_initial;
	struct user_namespace*child=calloc(1,sizeof(*child));
	if(!child)RET(ENOMEM);
	child->level=source->level==UINT32_MAX?UINT32_MAX:source->level+1;
	*out=&child->ns;
	return 0;
}

static void user_release(ns_common*common){
	free(container_of(common,struct user_namespace,ns));
}

static const ns_ops user_ops={
	.create=user_create,
	.release=user_release,
};

static namespace_type namespace_type_user = {
	.name = "user",
	.clone_flag = CLONE_NEWUSER,
	.index = NS_USER,
	.enabled = false,
	.initial = &user_initial.ns,
	.ops = &user_ops,
};
REGISTER_NAMESPACE(user);

#ifdef CONFIG_FULL_SELFTEST
bool userns_test_set_enabled(bool enabled){
	bool old=namespace_type_user.enabled;
	namespace_type_user.enabled=enabled;
	return old;
}
#endif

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
