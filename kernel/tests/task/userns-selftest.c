/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * User namespace ownership and capability ancestry checks.
 *
 * The owner assertions and non-initial owner capability case protect the
 * namespace boundary introduced by N1.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/tests/selftest.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/user.h>
#include"../../task/task.h"

static int userns_selftest(void){
	nsproxy*initial=NULL,*fresh=NULL;
	ns_common*init_user;
	struct user_namespace fake_child={0};
	ns_common owned={0};
	task*t=task_current();
	mm_struct*saved_mm=NULL,*test_mm=NULL;
	uint64_t saved_caps;
	uid_t saved_uid;
	gid_t saved_gid;
	bool fake_parent=false,caps_changed=false;
	uint64_t flags=CLONE_NEWNS|CLONE_NEWUTS|CLONE_NEWIPC|CLONE_NEWPID|
		CLONE_NEWCGROUP|CLONE_NEWTIME;
	int r=0;
	namespace_type*type;
	if(!t||(init_user=ns_initial(NS_USER))==NULL)return ESRCH;
	if(!(initial=nsproxy_initial()))return ENOMEM;
	if(nsproxy_prepare(initial,flags,&fresh)!=0||!fresh){
		r=EIO;
		goto out;
	}
	for(uint8_t i=0;i<NS_INDEX_MAX;i++){
		type=ns_type_by_index(i);
		if(!type||!(flags&type->clone_flag))continue;
		if(!fresh->ns[i]||fresh->ns[i]->owner!=init_user){
			r=EINVAL;
			break;
		}
	}
	if(!r&&(!fresh->pid_for_children||fresh->pid_for_children->owner!=init_user))
		r=EINVAL;
	if(!r&&(!fresh->time_for_children||fresh->time_for_children->owner!=init_user))
		r=EINVAL;
	if(r)goto out;
	fake_child.ns.type=ns_type_by_index(NS_USER);
	fake_child.ns.state=NS_LIVE;
	fake_child.ns.refs=1;
	fake_child.ns.parent=ns_get(init_user);
	fake_parent=true;
	owned.type=ns_type_by_index(NS_MNT);
	owned.state=NS_LIVE;
	owned.refs=1;
	owned.owner=&fake_child.ns;
	saved_caps=t->cap_effective;
	saved_mm=t->mm;
	if(!saved_mm&&!(test_mm=mm_new())){
		r=ENOMEM;
		goto out;
	}
	if(test_mm)t->mm=test_mm;
	t->cap_effective=NS_CAP_FULL;
	caps_changed=true;
	/* An unstamped object cannot manufacture a creator relationship. */
	if(ns_capable(&owned,NS_CAP_SYS_ADMIN))r=EPERM;
	if(!r&&userns_stamp_creator(&fake_child,t)!=0)r=EIO;
	if(!r&&userns_stamp_creator(&fake_child,t)!=EBUSY)r=EIO;
	if(!ns_capable(&owned,NS_CAP_SYS_ADMIN))r=EPERM;
	t->cap_effective=0;
	if(ns_capable(&owned,NS_CAP_SYS_ADMIN))r=EPERM;
	t->cap_effective=NS_CAP_FULL;
	saved_uid=t->euid;
	saved_gid=t->egid;
	t->euid=saved_uid==UINT32_MAX?0:saved_uid+1;
	if(ns_capable(&owned,NS_CAP_SYS_ADMIN))r=EPERM;
	t->euid=saved_uid;
	t->egid=saved_gid==UINT32_MAX?0:saved_gid+1;
	if(ns_capable(&owned,NS_CAP_SYS_ADMIN))r=EPERM;
	t->egid=saved_gid;
out:
	if(caps_changed)t->cap_effective=saved_caps;
	if(test_mm){
		t->mm=saved_mm;
		mm_unref(test_mm);
	}
	if(fake_parent)ns_put(fake_child.ns.parent);
	nsproxy_put(fresh);
	nsproxy_put(initial);
	return r;
}

REGISTER_DRIVER_SELFTEST(userns,"userns",
	"user namespace ownership and capabilities",userns_selftest,SELFTEST_DEFAULT);
