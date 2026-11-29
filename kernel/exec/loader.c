#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<errno.h>
#include<string.h>
#include<list.h>
#include<kernel/core/kernel.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/exec.h>
#include<kernel/task/perm.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/vma.h>


exec_loader*exec_loader_new_with(const exec_loader_handler*hand){
	int r;
	if(unlikely(!hand))EPRET(EINVAL);
	exec_loader*loader=mm_mem_alloc(sizeof(exec_loader));
	if(unlikely(!loader))EPRET(ENOMEM);
	memset(loader,0,sizeof(exec_loader));
	loader->refcnt=1;
	loader->hand=hand;
	if(hand->init&&(r=hand->init(loader))!=0){
		exec_loader_unref(loader);
		EPRET(r);
	}
	return loader;
}

static const exec_loader_handler*exec_handler_find(const char*name){
	if(unlikely(!name))EPRET(EINVAL);
	FOREACH_INITDATA(INITDATA_EXEC_HANDLER,i){
		const exec_loader_handler*hand=i.data->value;
		if(!hand||strcasecmp(hand->name,name)!=0)continue;
		return hand;
	}
	EPRET(ENOEXEC);
}

exec_loader*exec_loader_new(const char*name){
	const exec_loader_handler*hand=exec_handler_find(name);
	if(!hand)return NULL;
	return exec_loader_new_with(hand);
}

static int exec_handler_file_flags(const exec_loader_handler*hand,file_flag*flags){
	if(!hand||!flags)return EINVAL;
	switch(hand->file_access){
		case EXEC_FILE_EXECUTABLE:*flags=FILE_ROX;return 0;
		case EXEC_FILE_LOADABLE:*flags=FILE_READ;return 0;
		default:return EINVAL;
	}
}

void exec_loader_unref(exec_loader*ld){
	if(unlikely(!ld))return;
	WARN_ON(ld->refcnt<=0);
	ld->refcnt--;
	if(ld->refcnt!=0)return;
	if(likely(ld->hand&&ld->hand->fini))
		ld->hand->fini(ld);
	if(ld->file)file_unref(ld->file);
	mm_mem_free(ld);
}

int exec_loader_load_file(exec_loader*ld,file*f){
	if(unlikely(!ld||!f||!ld->hand))RET(EINVAL);
	if(unlikely(ld->file))RET(EBUSY);
	if(unlikely(!ld->hand->load_head))RET(ENOTSUP);
	ld->file=file_ref(f);
	return ld->hand->load_head(ld);
}

int exec_loader_load_path(exec_loader*ld,const char*path){
	int ret;
	file*fin;
	file_flag flags;
	if(unlikely(!ld||!path))RET(EINVAL);
	CHKRET(exec_handler_file_flags(ld->hand,&flags));
	CHKRET(file_open_retry(NULL,&fin,path,flags));
	ret=exec_loader_load_file(ld,fin);
	file_unref(fin);
	return ret;
}

const exec_loader_handler*exec_loader_probe(file*f){
	int r;
	if(unlikely(!f))EPRET(EINVAL);
	if(unlikely(f->type!=FILE_NORMAL))EPRET(ENOEXEC);
	FOREACH_INITDATA(INITDATA_EXEC_HANDLER,i){
		const exec_loader_handler*hand=i.data->value;
		if(!hand||!hand->probe)continue;
		r=hand->probe(f);
		if(r==0)return hand;
		if(r!=ENOEXEC)EPRET(r);
	}
	EPRET(ENOEXEC);
}

exec_loader*exec_loader_new_file(file*f){
	int ret;
	exec_loader*loader;
	const exec_loader_handler*hand;
	hand=exec_loader_probe(f);
	if(unlikely(!hand))return NULL;
	loader=exec_loader_new_with(hand);
	if(unlikely(!loader))return NULL;
	ret=exec_loader_load_file(loader,f);
	if(likely(ret==0))return loader;
	exec_loader_unref(loader);
	EPRET(ret);
}

exec_loader*exec_loader_new_path(const char*path){
	int ret;
	file*fin;
	exec_loader*loader;
	if(unlikely(!path))EPRET(EINVAL);
	ret=file_open_retry(NULL,&fin,path,FILE_ROX);
	if(unlikely(ret!=0))EPRET(ret);
	loader=exec_loader_new_file(fin);
	file_unref(fin);
	return loader;
}

void exec_image_discard(exec_image*image){
	if(!image)return;
	if(image->binding&&image->binding->ops->release)image->binding->ops->release(image->binding,NULL);
	mm_unref(image->mm);
	memset(image,0,sizeof(*image));
}

static void exec_image_set_ids(file*f,exec_image*image);

static bool file_is_kifs(file *f)
{
	return f && f->fs && f->fs->drv && !strcmp(f->fs->drv->name, "kifs");
}

int exec_image_prepare_file(file*f,const exec_request*request,exec_image*image){
	int r;
	exec_loader*loader;
	task *current;
	if(unlikely(!f||!request||!request->path||!image))RET(EINVAL);
	memset(image,0,sizeof(*image));
	image->nondumpable=file_permission(f,PERM_READ)!=0;
	// settled first: what the image is told of the ids it runs with, AT_SECURE among them, goes by them
	if(!request->no_set_id)exec_image_set_ids(f,image);
	image->kifs_ino = file_is_kifs(f) ? f->ino : 0;
	current = task_current();
	image->role_secure = current &&
		(current->aux_role_pending != AUX_ROLE_ACCESSIBILITY ||
		 (image->kifs_ino && current->aux_role_image == image->kifs_ino)) &&
		(current->aux_role_pending ||
		((current->aux_role == AUX_ROLE_MANAGER ||
		  current->aux_role == AUX_ROLE_ACCESSIBILITY) && image->kifs_ino &&
		current->aux_role_image == image->kifs_ino));
	if(request->format){
		loader=exec_loader_new(request->format);
		if(loader){
			r=loader->hand->probe?loader->hand->probe(f):ENOEXEC;
			if(!r)r=exec_loader_load_file(loader,f);
			if(r){
				exec_loader_unref(loader);
				RET(r);
			}
		}
	}else loader=exec_loader_new_file(f);
	if(unlikely(!loader))RET(errno?:ENOEXEC);
	if(!loader->hand->prepare)r=ENOEXEC;
	else r=loader->hand->prepare(loader,request,image);
	exec_loader_unref(loader);
	if(r!=0){
		exec_image_discard(image);
		RET(r);
	}
	return 0;
}

int exec_image_prepare(const char*path,char*const argv[],char*const envp[],exec_image*image){
	exec_request request={.path=path,.argv=argv,.envp=envp};
	return exec_image_prepare_request(&request,image);
}

/*
 * A set-user-id or set-group-id program runs as its owner or group, unless
 * its filesystem is mounted nosuid, or keeps no owners: there every file
 * reads as root's, and anyone who may write one could make it run as root.
 */
static void exec_image_set_ids(file*f,exec_image*image){
	task*t=task_current();
	file_perm perm;
	// nor for a process that gave up gaining privileges
	if(t&&t->no_new_privs)return;
	if(f->url_view||(f->fs&&(f->fs->mount_flags&MS_NOSUID))||
		file_get_perm(f,&perm))return;
	if(!perm.owned){
		file_perm_fini(&perm);
		return;
	}
	if((image->set_uid=perm.mode&S_ISUID))image->uid=perm.uid;
	// without group execute, the bit marks mandatory locking instead
	if((image->set_gid=(perm.mode&(S_ISGID|S_IXGRP))==(S_ISGID|S_IXGRP)))image->gid=perm.gid;
	file_perm_fini(&perm);
}

int exec_image_prepare_request(const exec_request*request,exec_image*image){
	int r;
	file*f;
	file_flag flags=FILE_ROX;
	if(unlikely(!request||!request->path||!*request->path||!image))RET(EINVAL);
	memset(image,0,sizeof(*image));
	if(request->format){
		const exec_loader_handler*hand=exec_handler_find(request->format);
		if(!hand)RET(errno?:ENOEXEC);
		CHKRET(exec_handler_file_flags(hand,&flags));
	}
	flags|=(file_flag)request->file_flags;
	task*current=task_current();
	file*parent=request->path[0]!='/'&&current?task_get_cwd(current):NULL;
	r=file_open_retry(parent,&f,request->path,flags);
	if(parent)file_unref(parent);
	if(r!=0)RET(r);
	r=exec_image_prepare_file(f,request,image);
	file_unref(f);
	if(r!=0)RET(r);
	return 0;
}
