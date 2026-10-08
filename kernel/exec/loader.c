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

exec_loader*exec_loader_new(const char*name){
	if(unlikely(!name))EPRET(EINVAL);
	FOREACH_INITDATA(INITDATA_EXEC_HANDLER,i){
		const exec_loader_handler*hand=i.data->value;
		if(!hand||strcasecmp(hand->name,name)!=0)continue;
		return exec_loader_new_with(hand);
	}
	EPRET(ENOEXEC);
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
	if(unlikely(!ld||!path))RET(EINVAL);
	CHKRET(file_open(NULL,&fin,path,FILE_ROX));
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
	ret=file_open(NULL,&fin,path,FILE_ROX);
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

int exec_image_prepare_file(file*f,const exec_request*request,exec_image*image){
	int r;
	exec_loader*loader;
	if(unlikely(!f||!request||!request->path||!image))RET(EINVAL);
	memset(image,0,sizeof(*image));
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

int exec_image_prepare_request(const exec_request*request,exec_image*image){
	int r;
	file*f;
	if(unlikely(!request||!request->path||!*request->path||!image))RET(EINVAL);
	memset(image,0,sizeof(*image));
	task*current=task_current();
	file*parent=request->path[0]!='/'&&current?current->cwd:NULL;
	CHKRET(file_open(parent,&f,request->path,FILE_ROX));
	r=exec_image_prepare_file(f,request,image);
	file_unref(f);
	if(r!=0)RET(r);
	return 0;
}
