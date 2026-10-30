/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPC namespace: System V shared memory tables are private to it.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/ipc.h>
#include"../task/task.h"
#undef TAG
#define TAG "ns"

static ipc_namespace ipc_initial={
	.ns={.state=NS_LIVE,.refs=1},
};

static int ipc_create(ns_common*parent,ns_common**out){
	ipc_namespace*ns=calloc(1,sizeof(*ns));
	(void)parent;
	if(!ns)RET(ENOMEM);
	spinlock_init(&ns->shm.lock);
	*out=&ns->ns;
	return 0;
}

static void ipc_release(ns_common*common){
	ipc_namespace*ns=container_of(common,ipc_namespace,ns);
	ipc_shm_release(ns);
	free(ns);
}

static const ns_ops ipc_ops={
	.create=ipc_create,
	.release=ipc_release,
};

static namespace_type namespace_type_ipc={
	.name="ipc",
	.clone_flag=CLONE_NEWIPC,
	.index=NS_IPC,
	.enabled=true,
	.initial=&ipc_initial.ns,
	.ops=&ipc_ops,
};
REGISTER_NAMESPACE(ipc);

ipc_namespace*ipc_current(void){
	task*tsk=task_current();
	nsproxy*proxy;
	ns_common*common;
	if(!tsk||!(proxy=task_nsproxy_get(tsk)))return NULL;
	common=proxy->ns[NS_IPC];
	ns_get(common);
	nsproxy_put(proxy);
	return common?container_of(common,ipc_namespace,ns):NULL;
}
