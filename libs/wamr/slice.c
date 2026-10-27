/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"slice.h"
#include"wasm_export.h"
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>

struct wamr_slice{
	uint8_t*bytes;
	wasm_module_t module;
	wasm_module_inst_t instance;
	wasm_exec_env_t env;
	wasm_function_inst_t entry;
	bool initialized,ran;
};
union allocation{
	long double align;
	size_t size;
};

static size_t heap_used;
static bool active;

static void*slice_alloc(mem_alloc_usage_t usage,unsigned int size){
	union allocation*p;
	size_t total=(size_t)size+sizeof(*p);
	if((usage==Alloc_For_LinearMemory&&size>WAMR_MEMORY_LIMIT)||
		total>WAMR_HEAP_LIMIT-heap_used)return NULL;
	p=malloc(total);
	if(!p)return NULL;
	p->size=total;heap_used+=total;
	return p+1;
}

static void slice_release(mem_alloc_usage_t usage,void*ptr){
	union allocation*p=ptr;
	(void)usage;
	if(!p)return;
	p--;heap_used-=p->size;free(p);
}

static void*slice_realloc(mem_alloc_usage_t usage,bool mapped,void*ptr,unsigned int size){
	union allocation*p=ptr,*q;
	size_t old,total=(size_t)size+sizeof(*p);
	if(!ptr)return slice_alloc(usage,size);
	if(mapped||(usage==Alloc_For_LinearMemory&&size>WAMR_MEMORY_LIMIT))return NULL;
	p--;old=p->size;
	if(total>WAMR_HEAP_LIMIT-(heap_used-old))return NULL;
	q=realloc(p,total);
	if(!q)return NULL;
	q->size=total;heap_used=heap_used-old+total;
	return q+1;
}

struct cursor{
	const uint8_t*p,*end;
};

static bool read_u32(struct cursor*c,uint32_t*out){
	uint32_t value=0;
	for(unsigned int i=0;i<5&&c->p<c->end;i++){
		uint8_t b=*c->p++;
		if(i==4&&(b&0xf0))return false;
		value|=(uint32_t)(b&0x7f)<<(i*7);
		if(!(b&0x80)){ *out=value;return true; }
	}
	return false;
}

static bool name_is(const uint8_t*p,uint32_t len,const char*name){
	return len==strlen(name)&&!memcmp(p,name,len);
}

/* Reject every automatic entry before WAMR is allowed to instantiate. */
static bool preflight(const uint8_t*p,size_t len){
	struct cursor c={p+8,p+len};
	if(memcmp(p,"\0asm\1\0\0\0",8))return false;
	while(c.p<c.end){
		uint8_t id=*c.p++;
		uint32_t size,count,n,index;
		struct cursor section;
		if(!read_u32(&c,&size)||size>(size_t)(c.end-c.p))return false;
		section.p=c.p;section.end=c.p+size;c.p+=size;
		if(id==8)return false;
		if(id==2){
			if(!read_u32(&section,&count)||count||section.p!=section.end)return false;
		}else if(id==5){
			uint32_t flags,initial,maximum;
			if(!read_u32(&section,&count)||count>1)return false;
			if(count&&(!read_u32(&section,&flags)||flags>1||
				!read_u32(&section,&initial)||initial>512||
				(flags&&(!read_u32(&section,&maximum)||maximum<initial))))return false;
			if(section.p!=section.end)return false;
		}else if(id==7){
			if(!read_u32(&section,&count))return false;
			while(count--){
				if(!read_u32(&section,&n)||n>=(size_t)(section.end-section.p))return false;
				if(memchr(section.p,0,n)||name_is(section.p,n,"__post_instantiate")||
					name_is(section.p,n,"__wasm_call_ctors")||
					name_is(section.p,n,"_initialize"))return false;
				section.p+=n+1; /* name and export kind */
				if(!read_u32(&section,&index))return false;
			}
			if(section.p!=section.end)return false;
		}
	}
	return true;
}

void wamr_slice_free(struct wamr_slice*s){
	if(!s)return;
	if(s->env)wasm_runtime_destroy_exec_env(s->env);
	if(s->instance)wasm_runtime_deinstantiate(s->instance);
	if(s->module)wasm_runtime_unload(s->module);
	if(s->initialized)wasm_runtime_destroy();
	slice_release(Alloc_For_Runtime,s->bytes);
	slice_release(Alloc_For_Runtime,s);
	active=false;
}

struct wamr_slice*wamr_slice_load(const void*data,size_t len,char*error){
	struct wamr_slice*s;
	RuntimeInitArgs init={0};
	InstantiationArgs args={
		.default_stack_size=WAMR_STACK_LIMIT,
		.host_managed_heap_size=0,
		.max_memory_pages=WAMR_MEMORY_LIMIT/65536,
	};
	int32_t exports,i;
	unsigned int entries=0;

	error[0]=0;
	if(active||!data||len<8||len>WAMR_MODULE_LIMIT||!preflight(data,len)){
		snprintf(error,WAMR_ERROR_SIZE,"unsupported or malformed WASM module");
		return NULL;
	}
	s=slice_alloc(Alloc_For_Runtime,sizeof(*s));
	if(!s){ snprintf(error,WAMR_ERROR_SIZE,"WASM allocation limit or failure");return NULL; }
	memset(s,0,sizeof(*s));active=true;
	s->bytes=slice_alloc(Alloc_For_Runtime,len);
	if(!s->bytes)goto fail;
	memcpy(s->bytes,data,len);
	init.mem_alloc_type=Alloc_With_Allocator;
	init.mem_alloc_option.allocator.malloc_func=slice_alloc;
	init.mem_alloc_option.allocator.realloc_func=slice_realloc;
	init.mem_alloc_option.allocator.free_func=slice_release;
	init.running_mode=Mode_Interp;
	if(!wasm_runtime_full_init(&init))goto fail;
	s->initialized=true;
	s->module=wasm_runtime_load(s->bytes,len,error,WAMR_ERROR_SIZE);
	if(!s->module||wasm_runtime_get_import_count(s->module)!=0)goto fail;
	exports=wasm_runtime_get_export_count(s->module);
	if(exports<0)goto fail;
	for(i=0;i<exports;i++){
		wasm_export_t item;
		wasm_runtime_get_export_type(s->module,i,&item);
		if(strcmp(item.name,"script_main"))continue;
		if(item.kind!=WASM_IMPORT_EXPORT_KIND_FUNC||
			wasm_func_type_get_param_count(item.u.func_type)!=0||
			wasm_func_type_get_result_count(item.u.func_type)!=1||
			wasm_func_type_get_result_valkind(item.u.func_type,0)!=WASM_I32)goto fail;
		entries++;
	}
	if(entries!=1)goto fail;
	s->instance=wasm_runtime_instantiate_ex(s->module,&args,error,WAMR_ERROR_SIZE);
	if(!s->instance)goto fail;
	s->entry=wasm_runtime_lookup_function(s->instance,"script_main");
	s->env=wasm_runtime_create_exec_env(s->instance,WAMR_STACK_LIMIT);
	if(!s->entry||!s->env)goto fail;
	return s;
fail:
	if(!error[0])snprintf(error,WAMR_ERROR_SIZE,"WASM load, entry or allocation rejected");
	wamr_slice_free(s);
	return NULL;
}

int wamr_slice_run(struct wamr_slice*s,char*error){
	uint32_t result=0;
	const char*exception;
	if(!s||s->ran){
		snprintf(error,WAMR_ERROR_SIZE,"WASM entry already used or unavailable");
		return -1;
	}
	s->ran=true;
	wasm_runtime_set_instruction_count_limit(s->env,WAMR_FUEL_LIMIT);
	if(!wasm_runtime_call_wasm(s->env,s->entry,0,&result)){
		exception=wasm_runtime_get_exception(s->instance);
		snprintf(error,WAMR_ERROR_SIZE,"%s",exception?exception:"WASM trap");
		return -1;
	}
	if(result){
		snprintf(error,WAMR_ERROR_SIZE,"WASM script_main returned %d",(int32_t)result);
		return -1;
	}
	error[0]=0;
	return 0;
}
