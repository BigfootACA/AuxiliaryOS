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
#include<kernel/fs/mount-generation.h>
#include<kernel/task/fs.h>
#include"../task/task.h"
#undef TAG
#define TAG "ns"

static mnt_namespace mnt_initial={
	.ns={.state=NS_LIVE,.refs=1},
};
static list*all_namespaces;
static bool initial_tracked;
static spinlock all_lock=spinlock_initiator;

static void mnt_track_initial(void){
	spinlock_lock(&all_lock);
	if(!initial_tracked){
		list_obj_add(&all_namespaces,&mnt_initial.all);
		initial_tracked=true;
	}
	spinlock_unlock(&all_lock);
}

static void mnt_track(mnt_namespace*ns){
	spinlock_lock(&all_lock);
	list_obj_add(&all_namespaces,&ns->all);
	spinlock_unlock(&all_lock);
}

static int mnt_create(ns_common*parent,ns_common**out){
	mnt_namespace*src=parent?container_of(parent,mnt_namespace,ns):&mnt_initial;
	mnt_namespace*ns=calloc(1,sizeof(*ns));
	int r;
	if(!ns)RET(ENOMEM);
	mnt_track_initial();
	struct mount_remove_guard*copying;
	if((r=filesystem_mount_clone_begin(src,&copying))!=0){
		free(ns);
		return r;
	}
	if((r=filesystem_mount_namespace_clone(src,ns))!=0){
		filesystem_mount_clone_end(copying);
		free(ns);
		return r;
	}
	file*root=src->root?src->root:filesystem_get_root();
	if(root&&!(ns->root=file_mount_namespace_rebind(root,ns))){
		filesystem_mount_namespace_release(ns);
		filesystem_mount_clone_end(copying);
		free(ns);
		return ENOENT;
	}
	mnt_track(ns);
	filesystem_mount_clone_end(copying);
	*out=&ns->ns;
	return 0;
}

int mnt_ns_rebind_fs(mnt_namespace*ns,fs_context*ctx){
	file*root=fs_context_get_root(ctx),*cwd=fs_context_get_cwd(ctx);
	file*newroot=NULL,*newcwd=NULL;
	int r=0;
	if(!root&&filesystem_get_root())root=file_ref(filesystem_get_root());
	if(root&&!(newroot=file_mount_namespace_rebind(root,ns)))r=ENOENT;
	if(!r&&cwd&&!(newcwd=file_mount_namespace_rebind(cwd,ns)))r=ENOENT;
	if(!r&&newroot)fs_context_set_root(ctx,newroot);
	if(!r&&newcwd)fs_context_set_cwd(ctx,newcwd);
	if(newroot)file_unref(newroot);
	if(newcwd)file_unref(newcwd);
	if(root)file_unref(root);
	if(cwd)file_unref(cwd);
	return r;
}

static void mnt_release(ns_common*common){
	mnt_namespace*ns=container_of(common,mnt_namespace,ns);
	spinlock_lock(&all_lock);
	list_obj_strip(&all_namespaces,&ns->all);
	spinlock_unlock(&all_lock);
	filesystem_mount_namespace_release(ns);
	if(ns->root)file_unref(ns->root);
	filesystem_mount_notify_change();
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
	mnt_track_initial();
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

int mnt_ns_snapshot(mnt_namespace***out,size_t*count){
	mnt_namespace**list_alloc=NULL;
	size_t n=0,i=0;
	list*l;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	spinlock_lock(&all_lock);
	if((l=list_first(all_namespaces)))do{
		n++;
	}while((l=list_next(l)));
	if(n&&unlikely(!(list_alloc=malloc(n*sizeof(*list_alloc))))){
		spinlock_unlock(&all_lock);
		RET(ENOMEM);
	}
	if((l=list_first(all_namespaces)))do{
		mnt_namespace*ns=container_of(l,mnt_namespace,all);
		ns_common*held=ns_tryget(&ns->ns);
		if(held)list_alloc[i++]=container_of(held,mnt_namespace,ns);
	}while((l=list_next(l)));
	spinlock_unlock(&all_lock);
	*out=list_alloc,*count=i;
	return 0;
}
