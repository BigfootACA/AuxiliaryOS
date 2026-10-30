/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Cgroup namespace: pin the group whose subtree is the relative path root.
 * Controller state and resource accounting are deliberately not namespaced.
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
	const char*b,*h;
	size_t used=0;
	int r;
	if(!root||!cg||!buf||!len)RET(EINVAL);
	if((r=cgroup_path(root,base,sizeof(base)))!=0)return r;
	if((r=cgroup_path(cg,here,sizeof(here)))!=0)return r;
	if(!strcmp(base,"/"))return strlcpy(buf,here,len)>=len?ENAMETOOLONG:0;
	if(!strcmp(base,here))return strlcpy(buf,"/",len)>=len?ENAMETOOLONG:0;
	b=base+1,h=here+1;
	while(*b&&*h){
		const char*be=strchrnul(b,'/'),*he=strchrnul(h,'/');
		size_t bl=(size_t)(be-b),hl=(size_t)(he-h);
		if(bl!=hl||memcmp(b,h,bl))break;
		b=*be?be+1:be,h=*he?he+1:he;
	}
	while(*b){
		const char*next=strchrnul(b,'/');
		if(used+3>=len)RET(ENAMETOOLONG);
		memcpy(buf+used,"/..",3),used+=3;
		b=*next?next+1:next;
	}
	while(*h){
		const char*next=strchrnul(h,'/');
		size_t hl=(size_t)(next-h);
		if(used+hl+2>len)RET(ENAMETOOLONG);
		buf[used++]='/',memcpy(buf+used,h,hl),used+=hl;
		h=*next?next+1:next;
	}
	if(!used)buf[used++]='/';
	buf[used]=0;
	return 0;
}
