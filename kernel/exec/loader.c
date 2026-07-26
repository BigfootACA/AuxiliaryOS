#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<errno.h>
#include<string.h>
#include<list.h>
#include<kernel/kernel.h>
#include<kernel/filesystem.h>
#include<kernel/memory.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/exec.h>


exec_loader*exec_loader_new_with(exec_loader_handler*hand){
	if(unlikely(!hand))EPRET(EINVAL);
	exec_loader*loader=mm_mem_alloc(sizeof(exec_loader));
	if(unlikely(!loader))EPRET(ENOMEM);
	memset(loader,0,sizeof(exec_loader));
	loader->hand=hand;
	if(hand->init)hand->init(loader);
	return loader;
}

exec_loader*exec_loader_new(const char*name){
	FOREACH_INITDATA(INITDATA_EXEC_HANDLER,i){
		exec_loader_handler*hand=i.data->value;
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

exec_loader_handler*exec_loader_probe(file*f){
	if(unlikely(!f))EPRET(EINVAL);
	FOREACH_INITDATA(INITDATA_EXEC_HANDLER,i){
		exec_loader_handler*hand=i.data->value;
		if(!hand||!hand->probe)continue;
		if(hand->probe(f)!=0)continue;
		return hand;
	}
	EPRET(ENOEXEC);
}

exec_loader*exec_loader_new_file(file*f){
	int ret;
	exec_loader*loader;
	exec_loader_handler*hand;
	hand=exec_loader_probe(f);
	if(unlikely(!hand))EPRET(ENOEXEC);
	loader=exec_loader_new_with(hand);
	if(unlikely(!loader))EPRET(ENOMEM);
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
