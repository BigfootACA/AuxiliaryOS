/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"user-private.h"

static void free_strings(char**strings){
	size_t i;
	if(!strings)return;
	for(i=0;strings[i];i++)free(strings[i]);
	free(strings);
}

static char**copy_strings(char*const strings[]){
	size_t i,count=0;
	char**copy;
	if(strings)while(strings[count]){
		if(unlikely(count>=128))EPRET(E2BIG);
		count++;
	}
	copy=zalloc((count+1)*sizeof(*copy));
	if(unlikely(!copy))return NULL;
	for(i=0;i<count;i++)if(unlikely(!(copy[i]=strdup(strings[i])))){
		free_strings(copy);
		return NULL;
	}
	return copy;
}

static char*flatten_strings(char*const strings[],size_t*length){
	size_t total=0,len,at=0;
	char*out;
	if(!length)return NULL;
	if(strings)for(size_t i=0;strings[i];i++){
		len=strlen(strings[i])+1;
		if(len>SIZE_MAX-total)return NULL;
		total+=len;
	}
	out=malloc(total?:1);
	if(!out)return NULL;
	if(strings)for(size_t i=0;strings[i];i++){
		len=strlen(strings[i])+1;
		memcpy(out+at,strings[i],len);
		at+=len;
	}
	*length=total;
	return out;
}

void user_start_info_free(user_start_info*info){
	if(!info)return;
	exec_image_discard(&info->image);
	free_strings(info->argv);
	free_strings(info->envp);
	free(info->environ);
	free(info->format);
	if(info->release_context)info->release_context(info->context);
	for(size_t i=0;i<ARRAY_SIZE(info->stdio);i++)file_unref(info->stdio[i]);
	file_unref(info->cwd);
	free(info);
}

task*user_task_create_image(const char*name,exec_image*image){
	if(!image||!image->mm||!image->entry||!image->stack)EPRET(EINVAL);
	user_start_info*info=zalloc(sizeof(*info));
	if(!info)return NULL;
	strlcpy(info->path,name?:"user-image",sizeof(info->path));
	task*t=task_create_ex(name?:"user-image",user_task_entry,info,TASK_PRIORITY_DEFAULT,false);
	if(!t){
		user_start_info_free(info);
		return NULL;
	}
	info->prepared=true;
	info->image=*image;
	memzero(image,sizeof(*image));
	return t;
}

static task*user_task_create_args_common(
	const char*name,const char*path,char*const argv[],char*const envp[],
	bool is_init,const char*format,void*context,void(*release_context)(void*)
){
	task*t;
	user_start_info*info;
	if(unlikely(!path)){
		if(release_context)release_context(context);
		EPRET(EINVAL);
	}
	info=zalloc(sizeof(user_start_info));
	if(unlikely(!info)){
		if(release_context)release_context(context);
		EPRET(ENOMEM);
	}
	info->context=context;
	info->release_context=release_context;
	info->environ=flatten_strings(envp,&info->environ_len);
	if(envp&&!info->environ)goto fail;
	if(format){
		if(!(info->format=strdup(format)))goto fail;
		if(task_current()&&task_current()->files){
			info->inherit_stdio=true;
			for(size_t i=0;i<ARRAY_SIZE(info->stdio);i++)info->stdio[i]=fd_get(i);
			info->cwd=task_get_cwd(task_current());
		}
	}
	strlcpy(info->path,path,sizeof(info->path));
	if(unlikely(!(info->argv=copy_strings(argv))))goto fail;
	if(unlikely(!(info->envp=copy_strings(envp))))goto fail;
	/*
	 * Created joinable, so a caller that wants to wait for the process can.
	 * user_task_run() detaches it for the fire and forget case.
	 */
	t=task_create_ex(name?:"user",user_task_entry,info,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!t)){
		user_start_info_free(info);
		return NULL;
	}
	if(is_init){
		/*
		 * The normal allocator permanently skips PID 1. This task has not
		 * entered the scheduler list yet, so its process identity can be
		 * installed atomically before any other CPU can observe it.
		 */
		t->pid=1;
		t->tgid=1;
		t->ppid=0;
		t->pgid=1;
		t->sid=1;
	}
	return t;
fail:
	user_start_info_free(info);
	return NULL;
}

task*user_task_create_args(
	const char*name,const char*path,char*const argv[],char*const envp[]
){
	return user_task_create_args_common(name,path,argv,envp,false,NULL,NULL,NULL);
}

task*user_task_create_init_args(
	const char*name,const char*path,char*const argv[],char*const envp[]
){
	return user_task_create_args_common(name,path,argv,envp,true,NULL,NULL,NULL);
}

task*user_task_create_format_args(
	const char*name,const char*path,char*const argv[],char*const envp[],
	const char*format,void*context,void(*release_context)(void*)
){
	return user_task_create_args_common(name,path,argv,envp,false,format,context,release_context);
}

int user_task_set_stdio(struct task *t, file *input, file *output, file *error)
{
	file *streams[] = { input, output, error };
	user_start_info *info;

	if (!t || t->state != TASK_NEW || t->entrypoint != user_task_entry ||
	    !input || !output || !error)
		return EINVAL;
	info = t->arg;
	for (size_t i = 0; i < ARRAY_SIZE(streams); i++) {
		file *old = info->stdio[i];

		info->stdio[i] = file_ref(streams[i]);
		file_unref(old);
	}
	info->inherit_stdio = true;
	return 0;
}

int user_task_discard(task*t){
	if(!t||t->state!=TASK_NEW||t->entrypoint!=user_task_entry)return EINVAL;
	user_start_info*info=t->arg;
	t->arg=NULL;
	user_start_info_free(info);
	task_free(t);
	return 0;
}

task*user_task_create(const char*name,const char*path){
	char*argv[]={(char*)path,NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	return user_task_create_args(name,path,argv,envp);
}

int user_task_run(const char*name,const char*path){
	int r;
	task*t;
	if(unlikely(!(t=user_task_create(name,path))))RET(errno?:ENOMEM);
	task_detach(t);
	if(unlikely((r=task_start(t))!=0))RET(r);
	return 0;
}
