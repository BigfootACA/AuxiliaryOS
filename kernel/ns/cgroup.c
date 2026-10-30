/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Cgroup namespace: pin the group whose subtree is visible as root.
 */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/cgroup.h>
#include"../task/task.h"
#undef TAG
#define TAG "ns"

static cgroup_namespace cgroup_initial={
	.ns={.state=NS_LIVE,.refs=1},
	.root=&cgroup_root,
};

static int cgroup_ns_create(ns_common*parent,ns_common**out){
	cgroup_namespace*src=parent?container_of(parent,cgroup_namespace,ns):&cgroup_initial;
	cgroup_namespace*ns=calloc(1,sizeof(*ns));
	task*tsk=task_current();
	if(!ns)RET(ENOMEM);
	ns->root=tsk?cgroup_task_get(tsk):src->root;
	if(!ns->root)ns->root=&cgroup_root;
	*out=&ns->ns;
	return 0;
}

static void cgroup_ns_release(ns_common*common){
	cgroup_namespace*ns=container_of(common,cgroup_namespace,ns);
	cgroup_put(ns->root);
	free(ns);
}

static const ns_ops cgroup_ns_ops={
	.create=cgroup_ns_create,
	.release=cgroup_ns_release,
};

static namespace_type namespace_type_cgroup={
	.name="cgroup",
	.clone_flag=CLONE_NEWCGROUP,
	.index=NS_CGROUP,
	.enabled=true,
	.initial=&cgroup_initial.ns,
	.ops=&cgroup_ns_ops,
};
REGISTER_NAMESPACE(cgroup);

cgroup_namespace*cgroup_ns_current(void){
	task*tsk=task_current();
	nsproxy*proxy;
	ns_common*common;
	if(!tsk||!(proxy=task_nsproxy_get(tsk)))return NULL;
	common=proxy->ns[NS_CGROUP];
	ns_get(common);
	nsproxy_put(proxy);
	return common?container_of(common,cgroup_namespace,ns):NULL;
}

cgroup*cgroup_ns_root(cgroup_namespace*ns){
	return ns?cgroup_get(ns->root):NULL;
}

int cgroup_relative_path(cgroup*root,cgroup*cg,char*buf,size_t len){
	char here[FILE_PATH_MAX],base[FILE_PATH_MAX];
	size_t base_len;
	int r;
	if(!root||!cg||!buf||!len)RET(EINVAL);
	if((r=cgroup_path(root,base,sizeof(base)))!=0)return r;
	if((r=cgroup_path(cg,here,sizeof(here)))!=0)return r;
	base_len=strlen(base);
	if(base_len==1&&base[0]=='/')strlcpy(buf,here,len);
	else if(!strcmp(base,here))strlcpy(buf,"/",len);
	else if(!strncmp(here,base,base_len)&&here[base_len]=='/')
		strlcpy(buf,here+base_len,len);
	else RET(ENOENT);
	return 0;
}
