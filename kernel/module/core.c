/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "module"
#include"private.h"
#include<kernel/security/security.h>
#include<kernel/security/read-file.h>

module*modules;
mutex module_lock=mutex_initiator("module");
spinlock module_state_lock=spinlock_initiator;
static module*module_find(const char*name);

static int module_builtin_lookup(const char*name,const module_symbol**found){
	int r=ENOENT;
	FOREACH_INITDATA(INITDATA_MODULE_EXPORT,item){
		const module_symbol*symbol=item.data->value;
		if(strcmp(symbol->name,name))continue;
		if(!r)return EEXIST;
		if(found)*found=symbol;
		r=0;
	}
	return r;
}

bool module_name_valid(const char*name){
	if(!name||!*name||strlen(name)>=64)return false;
	for(const char*p=name;*p;p++)if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||
		(*p>='0'&&*p<='9')||*p=='_'||*p=='-'))return false;
	return true;
}

bool module_get(module*m){
	if(!m)return true;
	uintn_t flags=spinlock_lock_irqsave(&module_state_lock);
	bool allowed=m->state!=MODULE_GOING&&m->references<UINT_MAX;
	if(allowed)m->references++;
	spinlock_unlock_irqrestore(&module_state_lock,flags);
	return allowed;
}

void module_put(module*m){
	if(!m)return;
	uintn_t flags=spinlock_lock_irqsave(&module_state_lock);
	assert(m->references>0);
	m->references--;
	spinlock_unlock_irqrestore(&module_state_lock,flags);
}

static int module_dependency(module*m,module*provider){
	for(size_t i=0;i<m->ndependencies;i++)if(m->dependencies[i]==provider)return 0;
	if(m->ndependencies==MODULE_MAX_DEPS)return E2BIG;
	if(!module_get(provider))return EBUSY;
	m->dependencies[m->ndependencies++]=provider;
	return 0;
}

static int module_import(module*m,module*provider,const char*name,uint64_t*value){
	for(size_t i=0;i<provider->nexports;i++){
		const module_symbol*symbol=&provider->exports[i];
		if(strcmp(symbol->name,name))continue;
		if(symbol->gpl&&!m->gpl)return EPERM;
		int r=module_dependency(m,provider);
		if(r)return r;
		*value=(uintptr_t)symbol->address;
		return 0;
	}
	return ENOENT;
}

static int module_symbol_provider(const char*name,char*provider,size_t capacity){
	file*f;
	char*text=NULL;
	size_t size,used;
	int r=file_open_retry(NULL,&f,"/lib/modules/modules.symbols",FILE_READ);
	if(r)return r;
	if((r=file_get_size(f,&size)))goto done;
	if(size>65536){r=E2BIG;goto done;}
	if(!(text=malloc(size+1))){r=ENOMEM;goto done;}
	if((r=file_read(f,text,size,&used)))goto done;
	text[used]=0;
	char*cursor=text,*line;
	r=ENOENT;
	while((line=strsep(&cursor,"\n"))){
		char*at=strpbrk(line," \t");
		if(!at)continue;
		*at++=0;
		if(strcmp(line,name))continue;
		while(*at==' '||*at=='\t')at++;
		if(!module_name_valid(at)||strlen(at)>=capacity){r=ENOEXEC;break;}
		strcpy(provider,at),r=0;
		break;
	}
done:
	free(text);
	file_unref(f);
	return r;
}

int module_resolve(module*m,const char*name,bool weak,uint64_t*value){
	const module_symbol*symbol;
	int r;
	if(!strcmp(name,"__this_module")){*value=(uintptr_t)&m->self;return 0;}
	r=module_builtin_lookup(name,&symbol);
	if(!r){
		if(symbol->gpl&&!m->gpl)return EPERM;
		*value=(uintptr_t)symbol->address;
		return 0;
	}
	if(r!=ENOENT)return r;
	for(module*at=modules;at;at=at->next)if(at!=m&&at->state==MODULE_LIVE){
		r=module_import(m,at,name,value);
		if(r!=ENOENT)return r;
	}
	if(weak){*value=0;return 0;}
	char provider[64];
	r=module_symbol_provider(name,provider,sizeof(provider));
	if(!r){
		if((r=module_request_locked(provider,NULL,m->depth+1)))return r;
		module*at=module_find(provider);
		if(!at||at->state!=MODULE_LIVE)return ENOEXEC;
		r=module_import(m,at,name,value);
		return r==ENOENT?ENOEXEC:r;
	}
	if(r!=ENOENT)return r;
	log_warn("%s: unknown symbol %s",m->name,name);
	return ENOENT;
}

static module*module_find(const char*name){
	for(module*m=modules;m;m=m->next)if(!strcmp(m->name,name))return m;
	return NULL;
}

int module_pin_dependency(module*m,const char*name,unsigned depth){
	int r=module_request_locked(name,NULL,depth);
	if(r)return r;
	return module_dependency(m,module_find(name));
}

static int module_release(module*m){
	m->exports=NULL;
	m->nexports=0;
	if(m->dyndbg_start){
		dyndbg_unregister_module(m->dyndbg_start,m->dyndbg_count);
		m->dyndbg_start=NULL,m->dyndbg_count=0;
	}
	int r=module_memory_free(m);
	if(r){
		uintn_t flags=spinlock_lock_irqsave(&module_state_lock);
		if(m->state==MODULE_COMING)m->state=MODULE_GOING;
		spinlock_unlock_irqrestore(&module_state_lock,flags);
		return r;
	}
	module**at=&modules;
	while(*at&&*at!=m)at=&(*at)->next;
	if(*at)*at=m->next;
	for(size_t i=0;i<m->ndependencies;i++)module_put(m->dependencies[i]);
	free(m);
	return 0;
}

static int module_export_exists(module*owner,const char*name){
	int r=module_builtin_lookup(name,NULL);
	if(r!=ENOENT)return r?r:EEXIST;
	for(module*m=modules;m;m=m->next)if(m!=owner&&m->state==MODULE_LIVE)
		for(size_t i=0;i<m->nexports;i++)if(!strcmp(m->exports[i].name,name))return EEXIST;
	return 0;
}

int module_load_locked(const char*name,const void*image,size_t size,const char*args,unsigned depth){
	module*m;
	int r;
	if(!module_name_valid(name)||!image||!size)return EINVAL;
	if(size>MODULE_MAX_SIZE||(args&&strlen(args)>=1024))return E2BIG;
	if(depth>MODULE_MAX_DEPTH)return ELOOP;
	if((r=security_locked_down(LOCKDOWN_MODULE_SIGNATURE)))return r;
	if((r=security_kernel_load_data(READING_MODULE,image,size)))return r;
	if((m=module_find(name)))return m->state==MODULE_LIVE?EEXIST:ELOOP;
	if(!(m=zalloc(sizeof(*m))))return ENOMEM;
	strcpy(m->name,name);
	if(args)strcpy(m->args,args);
	m->depth=depth;
	m->self=m,m->state=MODULE_COMING,m->next=modules,modules=m;
	if((r=module_prepare(m,image,size,depth))){(void)module_release(m);return r;}
	if(m->dyndbg_start&&
		(r=dyndbg_register_module(m->name,m->dyndbg_start,m->dyndbg_count))){
		(void)module_release(m);return r;
	}
	for(size_t i=0;i<m->nexports;i++){
		if((r=module_export_exists(m,m->exports[i].name))){(void)module_release(m);return r;}
		for(size_t j=0;j<i;j++)if(!strcmp(m->exports[j].name,m->exports[i].name)){
			(void)module_release(m);
			return EEXIST;
		}
	}
	r=m->init();
	if(r){
		int error=r<0?-r:r;
		uintn_t flags=spinlock_lock_irqsave(&module_state_lock);
		unsigned refs=m->references;
		m->state=MODULE_GOING;
		spinlock_unlock_irqrestore(&module_state_lock,flags);
		if(m->dyndbg_start)
			dyndbg_unregister_module(m->dyndbg_start,m->dyndbg_count);
		if(refs)log_error("%s: failed init retains %u users",m->name,refs);
		else if((r=module_release(m)))log_error("%s: release failed: %s",m->name,strerror(r));
		return error;
	}
	uintn_t flags=spinlock_lock_irqsave(&module_state_lock);
	m->state=MODULE_LIVE;
	spinlock_unlock_irqrestore(&module_state_lock,flags);
	log_info("loaded %s (%zu bytes)",m->name,m->size);
	return 0;
}

int module_load(const char*name,const void*image,size_t size,const char*args){
	int r=mutex_lock(&module_lock);
	if(r)return r;
	r=module_load_locked(name,image,size,args,0);
	mutex_unlock(&module_lock);
	return r;
}

static int module_load_file_locked(const char*path,const char*args,unsigned depth){
	char name[64];
	file*f=NULL;
	void*image=NULL;
	size_t size,used;
	int r;
	if(!path)return EINVAL;
	const char*base=strrchr(path,'/');
	base=base?base+1:path;
	size_t length=strlen(base);
	if(length<4||strcmp(base+length-3,".ko")||length-3>=sizeof(name))return EINVAL;
	memcpy(name,base,length-3),name[length-3]=0;
	if(!module_name_valid(name))return EINVAL;
	if((r=file_open_retry(NULL,&f,path,FILE_READ)))return r;
	if((r=file_get_size(f,&size)))goto done;
	if(!size||size>MODULE_MAX_SIZE){r=E2BIG;goto done;}
	if((r=security_kernel_read_file(f,READING_MODULE,true)))goto done;
	if(!(image=malloc(size))){r=ENOMEM;goto done;}
	if((r=file_read(f,image,size,&used)))goto done;
	if(used!=size){r=EIO;goto done;}
	if((r=security_kernel_post_read_file(f,image,size,READING_MODULE)))goto done;
	r=module_load_locked(name,image,size,args,depth);
done:
	free(image);
	file_unref(f);
	return r;
}

int module_load_file(const char*path,const char*args){
	int r=mutex_lock(&module_lock);
	if(r)return r;
	r=module_load_file_locked(path,args,0);
	mutex_unlock(&module_lock);
	return r;
}

int module_request_locked(const char*name,const char*args,unsigned depth){
	char path[128];
	module*m;
	if(!module_name_valid(name))return EINVAL;
	int error=security_kernel_module_request(name);
	if(error)return error;
	if((m=module_find(name)))return m->state==MODULE_LIVE?0:ELOOP;
	snprintf(path,sizeof(path),"/lib/modules/%s.ko",name);
	return module_load_file_locked(path,args,depth);
}

int module_request_args(const char*name,const char*args){
	int r=mutex_lock(&module_lock);
	if(r)return r;
	r=module_request_locked(name,args,0);
	mutex_unlock(&module_lock);
	return r;
}

int module_request(const char*name){return module_request_args(name,NULL);}

int module_unload(const char*name){
	module*m;
	if(!module_name_valid(name))return EINVAL;
	int r=mutex_lock(&module_lock);
	if(r)return r;
	if(!(m=module_find(name))){r=ENOENT;goto done;}
	uintn_t flags=spinlock_lock_irqsave(&module_state_lock);
	enum module_state state=m->state;
	if(state==MODULE_GOING&&!m->references){
		spinlock_unlock_irqrestore(&module_state_lock,flags);
		log_info("reaping failed module %s",m->name);
		if((r=module_release(m)))goto done;
		goto done;
	}
	if(state!=MODULE_LIVE||m->references||!m->exit){
		spinlock_unlock_irqrestore(&module_state_lock,flags);
		r=EBUSY;goto done;
	}
	m->state=MODULE_GOING;
	spinlock_unlock_irqrestore(&module_state_lock,flags);
	if(m->exit&&(r=m->exit())){
		flags=spinlock_lock_irqsave(&module_state_lock);
		if(m->state==MODULE_GOING)m->state=state;
		spinlock_unlock_irqrestore(&module_state_lock,flags);
		if(r<0)r=-r;
		goto done;
	}
	log_info("unloaded %s",m->name);
	if((r=module_release(m)))goto done;
done:
	mutex_unlock(&module_lock);
	return r;
}
