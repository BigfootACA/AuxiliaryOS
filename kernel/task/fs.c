/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Root, working directory and umask are one filesystem context because
 * CLONE_FS shares all three and unshare(CLONE_FS) separates all three.
 */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fs.h>

fs_context*fs_context_new(file*root,file*cwd,mode_t umask){
	fs_context*ctx=calloc(1,sizeof(*ctx));
	if(unlikely(!ctx))return NULL;
	spinlock_init(&ctx->lock);
	ctx->refs=1;
	ctx->root=root?file_ref(root):NULL;
	ctx->cwd=cwd?file_ref(cwd):NULL;
	ctx->umask=umask;
	return ctx;
}

fs_context*fs_context_get(fs_context*ctx){
	if(!ctx)return NULL;
	__atomic_add_fetch(&ctx->refs,1,__ATOMIC_ACQ_REL);
	return ctx;
}

void fs_context_put(fs_context*ctx){
	file*root,*cwd;
	if(!ctx||__atomic_sub_fetch(&ctx->refs,1,__ATOMIC_ACQ_REL))return;
	spinlock_lock(&ctx->lock);
	root=ctx->root,cwd=ctx->cwd;
	ctx->root=NULL,ctx->cwd=NULL;
	spinlock_unlock(&ctx->lock);
	if(root)file_unref(root);
	if(cwd)file_unref(cwd);
	free(ctx);
}

fs_context*fs_context_clone(const fs_context*ctx){
	file*root=NULL,*cwd=NULL;
	mode_t umask=0;
	if(ctx){
		spinlock_lock((spinlock*)&ctx->lock);
		if(ctx->root)root=file_ref(ctx->root);
		if(ctx->cwd)cwd=file_ref(ctx->cwd);
		umask=ctx->umask;
		spinlock_unlock((spinlock*)&ctx->lock);
	}
	fs_context*clone=fs_context_new(root,cwd,umask);
	if(root)file_unref(root);
	if(cwd)file_unref(cwd);
	return clone;
}

file*fs_context_get_root(fs_context*ctx){
	file*root=NULL;
	if(!ctx)return NULL;
	spinlock_lock(&ctx->lock);
	if(ctx->root)root=file_ref(ctx->root);
	spinlock_unlock(&ctx->lock);
	return root;
}

file*fs_context_get_cwd(fs_context*ctx){
	file*cwd=NULL;
	if(!ctx)return NULL;
	spinlock_lock(&ctx->lock);
	if(ctx->cwd)cwd=file_ref(ctx->cwd);
	spinlock_unlock(&ctx->lock);
	return cwd;
}

mode_t fs_context_get_umask(fs_context*ctx){
	mode_t umask=0;
	if(!ctx)return 0;
	spinlock_lock(&ctx->lock);
	umask=ctx->umask;
	spinlock_unlock(&ctx->lock);
	return umask;
}

int fs_context_set_root(fs_context*ctx,file*root){
	file*old;
	if(unlikely(!ctx||!root))RET(EINVAL);
	root=file_ref(root);
	spinlock_lock(&ctx->lock);
	old=ctx->root;
	ctx->root=root;
	spinlock_unlock(&ctx->lock);
	if(old)file_unref(old);
	return 0;
}

int fs_context_set_cwd(fs_context*ctx,file*cwd){
	file*old;
	if(unlikely(!ctx||!cwd))RET(EINVAL);
	cwd=file_ref(cwd);
	spinlock_lock(&ctx->lock);
	old=ctx->cwd;
	ctx->cwd=cwd;
	spinlock_unlock(&ctx->lock);
	if(old)file_unref(old);
	return 0;
}

mode_t fs_context_set_umask(fs_context*ctx,mode_t mask){
	mode_t old;
	if(unlikely(!ctx))return 0;
	spinlock_lock(&ctx->lock);
	old=ctx->umask;
	ctx->umask=mask&0777;
	spinlock_unlock(&ctx->lock);
	return old;
}

int fs_context_pivot(fs_context*ctx,file*root,file*cwd){
	file*old_root,*old_cwd;
	if(unlikely(!ctx||!root||!cwd))RET(EINVAL);
	root=file_ref(root),cwd=file_ref(cwd);
	spinlock_lock(&ctx->lock);
	old_root=ctx->root,old_cwd=ctx->cwd;
	ctx->root=root,ctx->cwd=cwd;
	spinlock_unlock(&ctx->lock);
	if(old_root)file_unref(old_root);
	if(old_cwd)file_unref(old_cwd);
	return 0;
}
