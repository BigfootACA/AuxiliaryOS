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
#include<kernel/ns/capable.h>
#include<kernel/ns/file-cap.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/vma.h>
#include<kernel/security/security.h>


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

static void exec_image_set_ids(file*f,exec_image*image,bool no_set_id);

static bool file_is_kifs(file *f)
{
	return f && f->fs && f->fs->drv && !strcmp(f->fs->drv->name, "kifs");
}

static int exec_file_caps(file *f, exec_image *image, file_read_guard **guard)
{
	fs_driver *drv = f->fs ? f->fs->drv : NULL;
	task *current = task_current();
	uint8_t data[24];
	size_t size = 0;
	uint64_t permitted;
	uid_t euid;
	int r;
	if (!current || f->type != FILE_NORMAL || f->url_view ||
	    (f->fs && (f->fs->mount_flags & MS_NOSUID)) || !drv || !drv->fs_getxattr)
		return 0;
	r = file_read_guard_acquire(f, guard);
	if (r)
		return r;
	r = drv->fs_getxattr(f, FILE_CAP_XATTR, data, sizeof(data), &size);
	if (r == ENODATA || r == EOPNOTSUPP) {
		file_read_guard_release(*guard);
		*guard = NULL;
		return 0;
	}
	if (r == ERANGE)
		return EINVAL;
	if (r || (r = file_cap_decode(data, size, &image->file_caps)))
		return r;
	if (image->file_caps.rootid) {
		file_read_guard_release(*guard);
		*guard = NULL;
		return 0;
	}
	image->has_file_caps = true;
	permitted = (current->cap_bounding & image->file_caps.permitted) |
		    (current->cap_inheritable & image->file_caps.inheritable);
	if (image->file_caps.effective && (image->file_caps.permitted & ~permitted))
		return EPERM;
	euid = image->set_uid ? image->uid : current->euid;
	if (!(current->securebits & SECBIT_NOROOT) &&
	    !(current->uid && !euid) && (!current->uid || !euid))
		permitted = current->cap_bounding | current->cap_inheritable;
	image->caps_secure = current->uid &&
		(image->file_caps.effective || permitted != 0);
	return 0;
}

int exec_image_prepare_file(file*f,const exec_request*request,exec_image*image){
	int r;
	exec_loader*loader;
	task *current;
	file_read_guard *guard = NULL;
	if(unlikely(!f||!request||!request->path||!image))RET(EINVAL);
	memset(image,0,sizeof(*image));
	image->nondumpable=file_permission(f,PERM_READ)!=0;
	// settled first: what the image is told of the ids it runs with, AT_SECURE among them, goes by them
	exec_image_set_ids(f,image,request->no_set_id);
	r=exec_file_caps(f,image,&guard);
	if(r){file_read_guard_release(guard);return r;}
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
				file_read_guard_release(guard);
				RET(r);
			}
		}
	}else loader=exec_loader_new_file(f);
	if(unlikely(!loader)){file_read_guard_release(guard);RET(errno?:ENOEXEC);}
	if(!loader->hand->prepare)r=ENOEXEC;
	else {
		r=security_bprm_prepare_image(image,f);
		if(!r)r=loader->hand->prepare(loader,request,image);
	}
	exec_loader_unref(loader);
	if(r!=0){
		file_read_guard_release(guard);
		exec_image_discard(image);
		RET(r);
	}
	if(guard){
		if(!image->mm){file_read_guard_release(guard);return EINVAL;}
		image->mm->exec_guard=guard;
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
static void exec_image_set_ids(file*f,exec_image*image,bool no_set_id){
	task*t=task_current();
	file_perm perm;
	// Record set-id bits even when privilege gain will be suppressed.
	if(f->url_view||(f->fs&&(f->fs->mount_flags&MS_NOSUID))||
		file_get_perm(f,&perm))return;
	if(!perm.owned){
		file_perm_fini(&perm);
		return;
	}
	image->has_setid=(perm.mode&S_ISUID)||
		(perm.mode&(S_ISGID|S_IXGRP))==(S_ISGID|S_IXGRP);
	if(no_set_id||(t&&t->no_new_privs)){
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
