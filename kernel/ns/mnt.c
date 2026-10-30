/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Mount namespaces own separate mount tables over shared filesystems.
 */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/mnt.h>
#include<kernel/fs/filesystem.h>
#include"../task/task.h"
#undef TAG
#define TAG "ns"

static mnt_namespace mnt_initial={
	.ns={.state=NS_LIVE,.refs=1},
};

static int mnt_create(ns_common*parent,ns_common**out){
	mnt_namespace*src=parent?container_of(parent,mnt_namespace,ns):&mnt_initial;
	mnt_namespace*ns=calloc(1,sizeof(*ns));
	int r;
	if(!ns)RET(ENOMEM);
	if((r=filesystem_mount_namespace_clone(src,ns))!=0){
		free(ns);
		return r;
	}
	if(src->root)ns->root=file_ref(src->root);
	*out=&ns->ns;
	return 0;
}

static void mnt_release(ns_common*common){
	mnt_namespace*ns=container_of(common,mnt_namespace,ns);
	filesystem_mount_namespace_release(ns);
	if(ns->root)file_unref(ns->root);
	free(ns);
}

static const ns_ops mnt_ops={
	.create=mnt_create,
	.release=mnt_release,
};

static namespace_type namespace_type_mnt={
	.name="mnt",
	.clone_flag=CLONE_NEWNS,
	.index=NS_MNT,
	.enabled=true,
	.initial=&mnt_initial.ns,
	.ops=&mnt_ops,
};
REGISTER_NAMESPACE(mnt);

mnt_namespace*mnt_ns_current(void){
	nsproxy*proxy;
	ns_common*common;
	task*tsk=task_current();
	if(tsk){
		proxy=task_nsproxy_get(tsk);
		common=proxy?proxy->ns[NS_MNT]:NULL;
		ns_get(common);
		nsproxy_put(proxy);
	}else common=ns_get(ns_initial(NS_MNT));
	return common?container_of(common,mnt_namespace,ns):NULL;
}

struct file*mnt_ns_root(mnt_namespace*ns){
	return ns?file_ref(ns->root):NULL;
}
