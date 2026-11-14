/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * UTS namespace: the host and NIS domain names uname reports.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/uts.h>
#include"../task/task.h"
#undef TAG
#define TAG "ns"

static uts_namespace uts_initial={
	.ns={.state=NS_LIVE,.refs=1},
	.nodename="localhost",
	.domainname="(none)",
};

static int uts_create(ns_common*parent,ns_common**out){
	uts_namespace*src=parent?container_of(parent,uts_namespace,ns):&uts_initial;
	uts_namespace*ns=calloc(1,sizeof(*ns));
	if(!ns)RET(ENOMEM);
	spinlock_init(&ns->lock);
	spinlock_lock(&src->lock);
	memcpy(ns->nodename,src->nodename,sizeof(ns->nodename));
	memcpy(ns->domainname,src->domainname,sizeof(ns->domainname));
	spinlock_unlock(&src->lock);
	*out=&ns->ns;
	return 0;
}

static void uts_release(ns_common*common){
	free(container_of(common,uts_namespace,ns));
}

static const ns_ops uts_ops={
	.create=uts_create,
	.release=uts_release,
};

static namespace_type namespace_type_uts={
	.name="uts",
	.clone_flag=CLONE_NEWUTS,
	.index=NS_UTS,
	.enabled=true,
	.initial=&uts_initial.ns,
	.ops=&uts_ops,
};
REGISTER_NAMESPACE(uts);

uts_namespace*uts_current(void){
	task*tsk=task_current();
	nsproxy*proxy;
	ns_common*common;
	if(!tsk||!(proxy=task_nsproxy_get(tsk)))return NULL;
	common=proxy->ns[NS_UTS];
	ns_get(common);
	nsproxy_put(proxy);
	return common?container_of(common,uts_namespace,ns):NULL;
}

int uts_set_name(uts_namespace*ns,bool domain,const char*name,size_t len){
	char copy[65];
	if(!ns||!name||len>=sizeof(copy))RET(EINVAL);
	memzero(copy,sizeof(copy));
	memcpy(copy,name,len);
	spinlock_lock(&ns->lock);
	if(domain)memcpy(ns->domainname,copy,sizeof(copy));
	else memcpy(ns->nodename,copy,sizeof(copy));
	spinlock_unlock(&ns->lock);
	return 0;
}

static void uts_hostname_from_fdt(void){
	char name[sizeof(uts_initial.nodename)]={0};
	const char*compatible;
	int root,length;
	if(!fdt_virt_address||(root=of_path_offset(fdt_virt_address,"/"))<0)return;
	compatible=fdt_stringlist_get(fdt_virt_address,root,"compatible",0,&length);
	if(!compatible||length<=0)return;
	strlcpy(name,compatible,sizeof(name));
	for(char*c=name;*c;c++)if(*c==',')*c='-';
	spinlock_lock(&uts_initial.lock);
	memcpy(uts_initial.nodename,name,sizeof(name));
	spinlock_unlock(&uts_initial.lock);
}
REGISTER_TASK_INIT(uts_hostname_from_fdt);
