/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Namespace core, UTS isolation and nsfs handle identity.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/tests/selftest.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/nsfs.h>
#include<kernel/ns/uts.h>
#include<kernel/fs/filesystem.h>
#include"../../task/task.h"

static int ns_core_selftest(void){
	namespace_type*type=ns_type_by_index(NS_UTS);
	nsproxy*proxy=NULL,*fresh=NULL;
	uts_namespace*uts;
	ns_common*lookup;
	file*handle=NULL;
	task*tsk=task_current();
	int r=0;
	if(!type||!type->enabled||!type->initial)return ENOENT;
	if(!(uts=uts_current()))return ESRCH;
	lookup=ns_lookup_inum(ns_inum(&uts->ns));
	if(!lookup||lookup!=&uts->ns)r=EINVAL;
	ns_put(lookup);
	if(ns_inum(&uts->ns)==0||ns_instance(&uts->ns)==0)r=EINVAL;
	if(!(proxy=task_nsproxy_get(tsk))||!proxy->ns[NS_UTS])r=EFAULT;
	if(!r&&(r=nsproxy_prepare(proxy,CLONE_NEWUTS,&fresh))!=0)goto out;
	if(!r&&(fresh->ns[NS_UTS]==proxy->ns[NS_UTS]))r=EINVAL;
	if(!r&&!fresh->ns[NS_UTS])r=EFAULT;
	if(!r){
		uts_namespace*copy=container_of(fresh->ns[NS_UTS],uts_namespace,ns);
		char host[65];
		spinlock_lock(&copy->lock);
		memcpy(host,copy->nodename,sizeof(host));
		spinlock_unlock(&copy->lock);
		spinlock_lock(&uts->lock);
		r=memcmp(host,uts->nodename,sizeof(host))?EINVAL:0;
		spinlock_unlock(&uts->lock);
	}
	if(!r&&(r=nsfs_file_open(fresh->ns[NS_UTS],&handle))!=0)goto out;
	if(!r&&(!nsfs_file_is(handle)||handle->ino!=ns_inum(fresh->ns[NS_UTS])||
		handle->mode!=0444))r=EINVAL;
	if(handle)file_unref(handle);
	out:
	nsproxy_put(fresh);
	nsproxy_put(proxy);
	ns_put(&uts->ns);
	return r;
}

REGISTER_DRIVER_SELFTEST(ns_core,"ns-core","namespace core and UTS isolation",ns_core_selftest,SELFTEST_DEFAULT);
