/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ldso.h"
#include<dlfcn.h>
#include<link.h>

#define LDSO_HOME_MAX 128

char ldso_program[LDSO_PATH_MAX];

static int loader_lock;
static int loader_owner;
static unsigned loader_depth;
static unsigned long long next_order=1;
static unsigned long long load_adds;
static unsigned long long load_subs;
static char home_dir[LDSO_HOME_MAX];
static bool secure;
static char error_buf[LDSO_ERROR_MAX];
static int error_code;

static ldso_ref load_refs[LDSO_MAX_MODULES*(LDSO_MAX_DEPS+1)];

static int gettid(void){
	intn_t tid=ldso_syscall(SYS_gettid,0,0,0,0,0,0);
	return tid>0?(int)tid:0;
}

void ldso_lock(void){
	int tid=gettid();
	if(__atomic_load_n(&loader_owner,__ATOMIC_ACQUIRE)==tid){
		loader_depth++;
		return;
	}
	while(__atomic_exchange_n(&loader_lock,1,__ATOMIC_ACQUIRE)){
		(void)ldso_syscall(SYS_sched_yield,0,0,0,0,0,0);
	}
	loader_owner=tid;
	loader_depth=1;
}

void ldso_unlock(void){
	if(!loader_depth)return;
	if(--loader_depth)return;
	__atomic_store_n(&loader_owner,0,__ATOMIC_RELEASE);
	__atomic_store_n(&loader_lock,0,__ATOMIC_RELEASE);
}

static size_t append(char*out,size_t size,size_t used,const char*src){
	if(!src)return used;
	while(*src&&used+1<size)out[used++]=*src++;
	out[used]=0;
	return used;
}

void ldso_error_set(int error,const char*a,const char*b,const char*c){
	size_t used=0;
	ldso_lock();
	error_code=error;
	error_buf[0]=0;
	used=append(error_buf,sizeof(error_buf),used,a);
	used=append(error_buf,sizeof(error_buf),used,b);
	(void)append(error_buf,sizeof(error_buf),used,c);
	ldso_unlock();
}

void ldso_error_clear(void){
	ldso_lock();
	error_code=0;
	error_buf[0]=0;
	ldso_unlock();
}

int ldso_error_copy(char*buf,size_t size){
	int code;
	ldso_lock();
	code=error_code;
	if(buf&&size)ldso_strlcpy(buf,code?error_buf:"",size);
	ldso_unlock();
	return code;
}

static void copy_out(char*buf,size_t size){
	(void)ldso_error_copy(buf,size);
}

static const ldso_export exports[]={
	{"__ldso_dlopen",(uintn_t)__ldso_dlopen},
	{"__ldso_dlsym",(uintn_t)__ldso_dlsym},
	{"__ldso_dlclose",(uintn_t)__ldso_dlclose},
	{"__ldso_dladdr",(uintn_t)__ldso_dladdr},
	{"__ldso_dl_iterate_phdr",(uintn_t)__ldso_dl_iterate_phdr},
	{NULL,0},
};

uintn_t ldso_find_export(const char*name){
	if(!name)return 0;
	for(size_t i=0;exports[i].name;i++)
		if(!ldso_strcmp(exports[i].name,name))return exports[i].address;
	return 0;
}

static const char*base_name(const char*path){
	const char*slash=NULL;
	const char*base=path;
	if(!path)return "";
	for(;*path;path++)if(*path=='/')slash=path;
	return slash?slash+1:base;
}

static const char*main_path(void){
	return ldso_program[0]?ldso_program:ldso_mods[0].name;
}

static int origin_dir(
	char*out,size_t size,const ldso_module*requester
){
	const char*path=requester&&requester->name?requester->name:main_path();
	const char*slash;
	size_t length;
	/* The one who runs a program with more rights than its own picks the path. */
	if(secure||!path||!*path)return -1;
	slash=ldso_strrchr(path,'/');
	if(!slash){
		ldso_strlcpy(out,".",size);
		return 0;
	}
	length=(size_t)(slash-path);
	if(length+1>size)return -1;
	for(size_t i=0;i<length;i++)out[i]=path[i];
	out[length]=0;
	return 0;
}

int ldso_expand_origin(
	char*out,size_t size,const char*path,const ldso_module*requester
){
	char dir[LDSO_PATH_MAX];
	const char*suffix=NULL;
	size_t used;
	if(ldso_starts(path,"${ORIGIN}"))suffix=path+9;
	else if(ldso_starts(path,"$ORIGIN"))suffix=path+7;
	if(!suffix){
		ldso_strlcpy(out,path,size);
		return ldso_strlen(path)<size?0:-1;
	}
	if(origin_dir(dir,sizeof(dir),requester)!=0)return -1;
	used=append(out,size,0,dir);
	used=append(out,size,used,suffix);
	return suffix[0]&&!ldso_starts(suffix,"/")?-1:0;
}

static int join_path(
	char*out,size_t size,const char*dir,const char*name
){
	size_t used=0;
	if(*dir){
		used=append(out,size,used,dir);
		if(used&&out[used-1]!='/')used=append(out,size,used,"/");
	}
	used=append(out,size,used,name);
	return (used+1<size)?0:-1;
}

static int try_dir(
	char*out,size_t size,const char*dir,const char*name,
	const ldso_module*requester
){
	char expanded[LDSO_PATH_MAX];
	if(ldso_expand_origin(expanded,sizeof(expanded),dir,requester)!=0)return 0;
	if(join_path(out,size,expanded,name)!=0)return 0;
	return ldso_file_exists(out);
}

static int try_runpath(
	char*out,size_t size,const char*runpath,const char*name,
	const ldso_module*requester
){
	char entry[LDSO_PATH_MAX];
	size_t used=0;
	if(!runpath)return 0;
	for(;;){
		char ch=*runpath++;
		if(ch==':'||ch==0){
			entry[used]=0;
			if(used&&(!secure||entry[0]=='/')&&try_dir(out,size,entry,name,requester))return 1;
			used=0;
			if(!ch)break;
		}else if(used+1<sizeof(entry))entry[used++]=ch;
	}
	return 0;
}

int ldso_find_file(
	char*out,size_t size,const char*name,const ldso_module*requester
){
	char dir[LDSO_PATH_MAX];
	if(!name||!*name)return 0;
	if(ldso_strchr(name,'/')){
		if(ldso_expand_origin(out,size,name,requester)!=0)return 0;
		return ldso_file_exists(out);
	}
	if(requester&&try_runpath(out,size,requester->runpath,name,requester))
		return 1;
	if(try_dir(out,size,"/lib",name,requester))return 1;
	if(try_dir(out,size,"/usr/lib",name,requester))return 1;
	if(try_dir(out,size,"/usr/local/lib",name,requester))return 1;
	/* Last: anyone may have put a file with a system library's name there. */
	if(origin_dir(dir,sizeof(dir),requester)==0&&
		try_dir(out,size,dir,name,requester))return 1;
	if(home_dir[0]){
		if(join_path(dir,sizeof(dir),home_dir,".local/lib")==0&&
			try_dir(out,size,dir,name,requester))return 1;
	}
	return 0;
}

void ldso_rt_init(void*sp){
	uintn_t*stack=sp;
	home_dir[0]=0;
	if(!stack)return;
	uintn_t argc=stack[0];
	char**argv=(char**)(stack+1);
	char**envp=argv+argc+1;
	const char*path=NULL;
	char**end=envp;
	while(*end)end++;
	for(uintn_t*aux=(uintn_t*)(end+1);aux[0]!=AT_NULL;aux+=2){
		if(aux[0]==AT_SECURE&&aux[1])secure=true;
		else if(aux[0]==AT_EXECFN)path=(const char*)aux[1];
	}
	/* What was run, not what it was told it is called: libraries are looked up beside it. */
	if(path&&ldso_strlen(path)<sizeof(ldso_program))
		ldso_strlcpy(ldso_program,path,sizeof(ldso_program));
	if(secure)return;
	for(;envp&&*envp;envp++){
		if(!ldso_starts(*envp,"HOME="))continue;
		ldso_strlcpy(home_dir,(*envp)+5,sizeof(home_dir));
		break;
	}
}

ldso_module*ldso_module_alloc(void){
	for(size_t i=0;i<LDSO_MAX_MODULES;i++){
		ldso_module*mod=&ldso_mods[i];
		if(mod->used)continue;
		ldso_memset(mod,0,sizeof(*mod));
		mod->used=true;
		mod->name=mod->name_buf;
		mod->soname=mod->soname_buf;
		if(i>=ldso_mod_count)ldso_mod_count=i+1;
		return mod;
	}
	return NULL;
}

unsigned long long ldso_order_next(void){
	unsigned long long order=next_order;
	if(next_order<~0ULL)next_order++;
	return order;
}

ldso_module*ldso_global_next(unsigned long long*after){
	ldso_module*best=NULL;
	unsigned long long order=after?*after:0;
	for(size_t i=0;i<ldso_mod_count;i++){
		ldso_module*mod=&ldso_mods[i];
		if(!mod->used||!mod->global||mod->order<=order)continue;
		if(best&&best->order<=mod->order)continue;
		best=mod;
	}
	if(best&&after)*after=best->order;
	return best;
}

void ldso_module_free(ldso_module*mod){
	if(!mod)return;
	ldso_memset(mod,0,sizeof(*mod));
}

ldso_module*ldso_module_by_handle(void*handle){
	uintptr_t address=(uintptr_t)handle;
	uintptr_t first=(uintptr_t)&ldso_mods[0];
	uintptr_t end=first+sizeof(ldso_mods);
	uintptr_t stride=sizeof(ldso_mods[0]);
	if(address<first||address>=end||(address-first)%stride)return NULL;
	{
		ldso_module*mod=(ldso_module*)handle;
		if(!mod->used)return NULL;
		return mod;
	}
}

static int module_matches(ldso_module*mod,const char*name,const char*path){
	if(path)return !ldso_strcmp(mod->name,path);
	if(mod->soname[0]&&!ldso_strcmp(mod->soname,name))return 1;
	return !ldso_strcmp(base_name(mod->name),base_name(name));
}

ldso_module*ldso_module_loaded(const char*name,ldso_module*requester){
	char path[LDSO_PATH_MAX];
	const char*explicit_path=NULL;
	if(!name||!*name)return NULL;
	if(ldso_strchr(name,'/')){
		if(ldso_expand_origin(path,sizeof(path),name,requester)==0)explicit_path=path;
	}
	for(size_t i=0;i<ldso_mod_count;i++){
		ldso_module*mod=&ldso_mods[i];
		if(mod->used&&module_matches(mod,name,explicit_path))return mod;
	}
	return NULL;
}

static int context_ref(
	ldso_load_context*context,ldso_module*from,ldso_module*to
){
	if(!context->refs||context->ref_count>=context->ref_capacity){
		ldso_error_set(LDSO_ERR_MEMORY,"too many loader references",NULL,NULL);
		return -1;
	}
	context->refs[context->ref_count].from=from;
	context->refs[context->ref_count].to=to;
	context->ref_count++;
	return 0;
}

void ldso_load_context_init(ldso_load_context*context){
	if(!context)return;
	ldso_memset(context,0,sizeof(*context));
	context->refs=load_refs;
	context->ref_capacity=ARRAY_SIZE(load_refs);
}

int ldso_load_dependencies(ldso_module*mod,ldso_load_context*context){
	Elf_Dyn*dyn;
	if(!mod||!mod->dynamic||!mod->strtab)return -1;
	for(dyn=(Elf_Dyn*)mod->dynamic;dyn->d_tag!=DT_NULL;dyn++){
		const char*name;
		ldso_module*dep;
		if(dyn->d_tag!=DT_NEEDED)continue;
		if(mod->dep_count>=LDSO_MAX_DEPS){
			ldso_error_set(
				LDSO_ERR_DEPENDENCY,"too many dependencies: ",
				mod->name,NULL
			);
			return -1;
		}
		name=mod->strtab+(size_t)dyn->d_un.d_val;
		dep=ldso_load_tree(name,mod,context);
		if(!dep)return -1;
		if(context_ref(context,mod,dep)!=0){
			if(dep->refcount)dep->refcount--;
			return -1;
		}
		mod->deps[mod->dep_count++]=dep;
	}
	return 0;
}

static int context_add(ldso_load_context*context,ldso_module*mod){
	if(context->new_count>=LDSO_MAX_MODULES){
		ldso_error_set(LDSO_ERR_MEMORY,"too many loaded objects",NULL,NULL);
		return -1;
	}
	context->new_mods[context->new_count++]=mod;
	return 0;
}

ldso_module*ldso_load_tree(
	const char*name,ldso_module*requester,ldso_load_context*context
){
	char path[LDSO_PATH_MAX];
	ldso_module*mod;
	if(!name||!*name||!context){
		ldso_error_set(LDSO_ERR_OPEN,"empty library name",NULL,NULL);
		return NULL;
	}
	mod=ldso_module_loaded(name,requester);
	if(mod){
		mod->refcount++;
		return mod;
	}
	if(!ldso_find_file(path,sizeof(path),name,requester)){
		ldso_error_set(LDSO_ERR_OPEN,"cannot open ",name,NULL);
		return NULL;
	}
	mod=ldso_module_loaded(path,requester);
	if(mod){
		mod->refcount++;
		return mod;
	}
	mod=ldso_module_alloc();
	if(!mod){
		ldso_error_set(LDSO_ERR_MEMORY,"too many loaded objects",NULL,NULL);
		return NULL;
	}
	if(ldso_load_path(path,mod)!=0){
		ldso_module_free(mod);
		return NULL;
	}
	mod->order=ldso_order_next();
	if(ldso_parse_dynamic(mod)!=0){
		ldso_error_set(LDSO_ERR_FORMAT,"cannot parse dynamic section: ",path,NULL);
		(void)ldso_syscall(
			SYS_munmap,(intn_t)mod->map_base,(intn_t)mod->map_size,0,0,0,0
		);
		ldso_module_free(mod);
		return NULL;
	}
	mod->loading=true;
	if(context_add(context,mod)!=0){
		mod->loading=false;
		(void)ldso_syscall(
			SYS_munmap,(intn_t)mod->map_base,(intn_t)mod->map_size,0,0,0,0
		);
		ldso_module_free(mod);
		return NULL;
	}
	if(ldso_load_dependencies(mod,context)!=0){
		mod->loading=false;
		return NULL;
	}
	mod->loading=false;
	mod->refcount++;
	return mod;
}

void ldso_load_rollback(ldso_load_context*context){
	if(!context)return;
	for(size_t i=0;i<context->new_count;i++){
		ldso_module*mod=context->new_mods[i];
		if(mod&&mod->constructed)ldso_run_fini(mod);
	}
	for(size_t i=context->ref_count;i>0;i--){
		ldso_module*dep=context->refs[i-1].to;
		int is_new=0;
		if(!dep||!dep->used||!dep->refcount)continue;
		dep->refcount--;
		if(dep->refcount)continue;
		for(size_t j=0;j<context->new_count;j++)
			if(context->new_mods[j]==dep)is_new=1;
		if(!is_new)ldso_release_module(dep);
	}
	for(size_t i=context->new_count;i>0;i--){
		ldso_module*mod=context->new_mods[i-1];
		if(!mod||!mod->used)continue;
		if(mod->map_base&&mod->map_size)
			(void)ldso_syscall(
				SYS_munmap,(intn_t)mod->map_base,(intn_t)mod->map_size,0,0,0,0
			);
		ldso_module_free(mod);
	}
	context->new_count=0;
	context->ref_count=0;
	context->scope_count=0;
}

static int scope_add(ldso_load_context*context,ldso_module*mod){
	if(!mod||!mod->used)return 0;
	for(size_t i=0;i<context->scope_count;i++)
		if(context->scope[i]==mod)return 0;
	if(context->scope_count>=LDSO_MAX_MODULES){
		ldso_error_set(LDSO_ERR_MEMORY,"too many scoped objects",NULL,NULL);
		return -1;
	}
	context->scope[context->scope_count++]=mod;
	return 1;
}

static int scope_walk(ldso_load_context*context,ldso_module*mod){
	int added=scope_add(context,mod);
	if(added<0)return -1;
	if(!added)return 0;
	for(size_t i=0;i<mod->dep_count;i++)
		if(scope_walk(context,mod->deps[i])!=0)return -1;
	return 0;
}

int ldso_build_scope(ldso_load_context*context){
	ldso_module*mod;
	unsigned long long after=0;
	if(!context)return -1;
	context->scope_count=0;
	while((mod=ldso_global_next(&after)))
		if(scope_add(context,mod)<0)return -1;
	if(context->new_count&&scope_walk(context,context->new_mods[0])<0)
		return -1;
	for(size_t i=0;i<context->new_count;i++){
		mod=context->new_mods[i];
		ldso_memcpy(
			mod->scope,context->scope,
			context->scope_count*sizeof(context->scope[0])
		);
		mod->scope_count=context->scope_count;
	}
	return 0;
}

int ldso_relocate_tree(ldso_load_context*context){
	if(!context)return -1;
	if(ldso_build_scope(context)!=0)return -1;
	for(size_t i=context->new_count;i>0;i--)
		if(ldso_relocate(context->new_mods[i-1])!=0)return -1;
	return 0;
}

void ldso_init_tree(ldso_load_context*context){
	if(!context)return;
	for(size_t i=context->new_count;i>0;i--)
		ldso_run_init(context->new_mods[i-1]);
}

static void promote_walk(ldso_module*mod,ldso_module**seen,size_t*count){
	if(!mod||!mod->used)return;
	for(size_t i=0;i<*count;i++)if(seen[i]==mod)return;
	if(*count>=LDSO_MAX_MODULES*LDSO_MAX_DEPS)return;
	seen[(*count)++]=mod;
	mod->global=true;
	for(size_t i=0;i<mod->dep_count;i++)promote_walk(mod->deps[i],seen,count);
}

void ldso_promote_global(ldso_module*mod){
	static ldso_module*seen[LDSO_MAX_MODULES*LDSO_MAX_DEPS];
	size_t count=0;
	promote_walk(mod,seen,&count);
}

void ldso_release_module(ldso_module*mod){
	if(!mod||!mod->used)return;
	if(mod->nodelete)return;
	if(mod->constructed&&!mod->destroyed)ldso_run_fini(mod);
	for(size_t i=mod->dep_count;i>0;i--){
		ldso_module*dep=mod->deps[i-1];
		if(dep&&dep->refcount)dep->refcount--;
		if(dep&&!dep->refcount)ldso_release_module(dep);
	}
	if(mod->map_base&&mod->map_size)
		(void)ldso_syscall(
			SYS_munmap,(intn_t)mod->map_base,(intn_t)mod->map_size,0,0,0,0
		);
	load_subs++;
	ldso_module_free(mod);
}

static int flags_valid(int mode){
	int allowed=RTLD_LAZY|RTLD_NOW|RTLD_NOLOAD|RTLD_GLOBAL|RTLD_NODELETE;
	return !(mode&~allowed);
}

void*__ldso_dlopen(const char*file,int mode,char*error,size_t error_size){
	ldso_load_context context;
	ldso_module*mod=NULL;
	ldso_load_context_init(&context);
	ldso_lock();
	ldso_error_clear();
	if(!flags_valid(mode)){
		ldso_error_set(LDSO_ERR_FLAGS,"unsupported dlopen flags",NULL,NULL);
		goto unlock_fail;
	}
	if(!file){
		ldso_unlock();
		return &ldso_mods[0];
	}
	if(!*file){
		ldso_error_set(LDSO_ERR_OPEN,"empty library name",NULL,NULL);
		goto unlock_fail;
	}
	if(mode&RTLD_NOLOAD){
		mod=ldso_module_loaded(file,&ldso_mods[0]);
		if(!mod){
			ldso_error_set(LDSO_ERR_NOLOAD,"library is not loaded: ",file,NULL);
			goto unlock_fail;
		}
		mod->refcount++;
		if(mode&RTLD_GLOBAL)ldso_promote_global(mod);
		if(mode&RTLD_NODELETE)mod->nodelete=true;
		ldso_unlock();
		return mod;
	}
	mod=ldso_load_tree(file,&ldso_mods[0],&context);
	if(!mod){
		ldso_load_rollback(&context);
		goto unlock_fail;
	}
	if(context_ref(&context,NULL,mod)!=0){
		if(mod->refcount)mod->refcount--;
		ldso_load_rollback(&context);
		goto unlock_fail;
	}
	if(ldso_relocate_tree(&context)!=0){
		ldso_load_rollback(&context);
		goto unlock_fail;
	}
	if(mode&RTLD_NODELETE)mod->nodelete=true;
	if(mode&RTLD_GLOBAL)ldso_promote_global(mod);
	ldso_init_tree(&context);
	load_adds+=context.new_count;
	ldso_unlock();
	return mod;
unlock_fail:
	copy_out(error,error_size);
	ldso_unlock();
	return NULL;
}

int __ldso_dlsym(
	void*handle,const char*name,void**result,char*error,size_t error_size
){
	Elf_Sym*symbol=NULL;
	ldso_module*owner=NULL;
	uintn_t exported;
	int found=0;
	if(result)*result=NULL;
	ldso_lock();
	ldso_error_clear();
	if(!name||!*name){
		ldso_error_set(LDSO_ERR_SYMBOL,"empty symbol name",NULL,NULL);
		goto unlock_fail;
	}
	exported=ldso_find_export(name);
	if(exported)found=1;
	else if(handle==RTLD_DEFAULT)
		found=ldso_lookup_global(name,&owner,&symbol);
	else if(handle==RTLD_NEXT){
		ldso_error_set(LDSO_ERR_UNSUPPORTED,"RTLD_NEXT is not supported",NULL,NULL);
		goto unlock_fail;
	}else{
		owner=ldso_module_by_handle(handle);
		if(!owner){
			ldso_error_set(LDSO_ERR_HANDLE,"invalid library handle",NULL,NULL);
			goto unlock_fail;
		}
		if(owner==&ldso_mods[0])
			found=ldso_lookup_global(name,&owner,&symbol);
		else found=ldso_lookup_group(owner,name,&owner,&symbol);
	}
	if(!found){
		ldso_error_set(LDSO_ERR_SYMBOL,"symbol not found: ",name,NULL);
		goto unlock_fail;
	}
	if(symbol&&ELF_ST_TYPE(symbol->st_info)==STT_TLS){
		ldso_error_set(LDSO_ERR_TLS,"thread-local symbol is not supported: ",name,NULL);
		goto unlock_fail;
	}
	if(result)*result=exported?(void*)(uintptr_t)exported:
		(void*)(uintptr_t)(owner->base+(uintn_t)symbol->st_value);
	ldso_unlock();
	return 0;
unlock_fail:
	copy_out(error,error_size);
	ldso_unlock();
	return -1;
}

int __ldso_dlclose(void*handle,char*error,size_t error_size){
	ldso_module*mod;
	ldso_lock();
	ldso_error_clear();
	mod=ldso_module_by_handle(handle);
	if(!mod){
		ldso_error_set(LDSO_ERR_HANDLE,"invalid library handle",NULL,NULL);
		goto fail;
	}
	if(mod==&ldso_mods[0]){
		ldso_unlock();
		return 0;
	}
	if(mod->loading){
		ldso_error_set(LDSO_ERR_HANDLE,"library is still loading: ",mod->name,NULL);
		goto fail;
	}
	if(mod->refcount)mod->refcount--;
	if(!mod->refcount)ldso_release_module(mod);
	ldso_unlock();
	return 0;
fail:
	copy_out(error,error_size);
	ldso_unlock();
	return -1;
}

static ldso_module*module_at(uintptr_t address){
	for(size_t i=0;i<ldso_mod_count;i++){
		ldso_module*mod=&ldso_mods[i];
		if(!mod->used||!mod->map_base||!mod->map_size)continue;
		if(address>=mod->map_base&&address-mod->map_base<mod->map_size)
			return mod;
	}
	return NULL;
}

int __ldso_dladdr(
	const void*address,void*info_ptr,char*error,size_t error_size
){
	Dl_info*info=info_ptr;
	ldso_module*mod;
	Elf_Sym*best=NULL;
	const char*best_name=NULL;
	uintn_t best_address=0;
	uintptr_t target=(uintptr_t)address;
	ldso_lock();
	ldso_error_clear();
	if(!info){
		ldso_error_set(LDSO_ERR_HANDLE,"invalid dladdr result",NULL,NULL);
		goto fail;
	}
	mod=module_at(target);
	if(!mod)goto not_found;
	for(size_t i=0;i<mod->sym_count;i++){
		Elf_Sym*symbol=&mod->symtab[i];
		uintn_t candidate;
		const char*symbol_name=NULL;
		if(!symbol->st_value||!ldso_symbol_exported(symbol)||
			ELF_ST_TYPE(symbol->st_info)==STT_TLS)
			continue;
		if(symbol->st_value>~(uintn_t)0-mod->base||
			ldso_module_string(mod,symbol->st_name,&symbol_name)!=0)
			continue;
		candidate=mod->base+(uintn_t)symbol->st_value;
		if(!ldso_module_readable(mod,candidate,1,NULL))continue;
		if(candidate>target||(best&&candidate<best_address))continue;
		best=symbol;
		best_name=symbol_name;
		best_address=candidate;
		if(candidate==target)break;
	}
	if(!best)goto not_found;
	info->dli_fname=mod->name;
	info->dli_fbase=(void*)(uintptr_t)mod->base;
	info->dli_sname=best_name;
	info->dli_saddr=best?(void*)(uintptr_t)best_address:NULL;
	ldso_unlock();
	return 1;
not_found:
	ldso_unlock();
	return 0;
fail:
	copy_out(error,error_size);
	ldso_unlock();
	return 0;
}

int __ldso_dl_iterate_phdr(
	int(*callback)(struct dl_phdr_info*,size_t,void*),
	void*data,char*error,size_t error_size
){
	int result=0;
	ldso_lock();
	ldso_error_clear();
	if(!callback){
		ldso_error_set(LDSO_ERR_HANDLE,"invalid dl_iterate_phdr callback",NULL,NULL);
		copy_out(error,error_size);
		ldso_unlock();
		return 0;
	}
	for(size_t i=0;i<ldso_mod_count&&!result;i++){
		struct dl_phdr_info info;
		ldso_module*mod=&ldso_mods[i];
		if(!mod->used||!mod->phdr)continue;
		ldso_memset(&info,0,sizeof(info));
		info.dlpi_addr=mod->base;
		info.dlpi_name=mod->name;
		info.dlpi_phdr=(const Elf_Phdr*)(uintptr_t)mod->phdr;
		info.dlpi_phnum=(dlpi_phnum_t)mod->phnum;
		info.dlpi_adds=load_adds;
		info.dlpi_subs=load_subs;
		result=callback(&info,sizeof(info),data);
	}
	ldso_unlock();
	return result;
}
