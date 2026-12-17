/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"slice.h"
#include"wasm_export.h"
#include<errno.h>
#include<pthread.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<time.h>

struct wamr_slice{
	uint8_t*bytes;
	wasm_module_t module;
	wasm_module_inst_t instance;
	wasm_exec_env_t env;
	wasm_function_inst_t entry;
	pthread_t owner;
	bool initialized,running,ran;
};
struct block{
	size_t size;
	struct block*next;
	bool used;
};
#define BLOCK_HEADER ((sizeof(struct block)+15)&~(size_t)15)

static union{
	long double align;
	uint8_t bytes[WAMR_HEAP_LIMIT];
}arena;
static struct block*blocks=(struct block*)arena.bytes;
#ifdef WAMR_SLICE_SELFTEST
static size_t heap_used;
#define heap_used_reset() (heap_used=0)
#define heap_used_add(n) (heap_used+=(n))
#define heap_used_sub(n) (heap_used-=(n))
#else
#define heap_used_reset() ((void)0)
#define heap_used_add(n) ((void)(n))
#define heap_used_sub(n) ((void)(n))
#endif
static bool active;
static pthread_mutex_t arena_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t arena_cond=PTHREAD_COND_INITIALIZER;
static volatile bool deadline_armed,deadline_hit;

struct deadline{
	pthread_t thread;
};
static struct deadline deadline;

static uint64_t clock_us(clockid_t id){
	struct timespec ts;
	if(clock_gettime(id,&ts))return 0;
	return (uint64_t)ts.tv_sec*1000000+(uint64_t)ts.tv_nsec/1000;
}

static void*deadline_watch(void*arg){
	struct timespec slice={.tv_nsec=1000000};
	uint64_t end=clock_us(CLOCK_MONOTONIC)+(uint64_t)WAMR_DEADLINE_MS*1000;
	(void)arg;
	while(__atomic_load_n(&deadline_armed,__ATOMIC_ACQUIRE))
		if(clock_us(CLOCK_MONOTONIC)>=end){
			__atomic_store_n(&deadline_hit,true,__ATOMIC_RELEASE);
			wasm_runtime_terminate((wasm_module_inst_t)arg);
			break;
		}else nanosleep(&slice,NULL);
	return NULL;
}

static size_t align_block(size_t n){
	return (n+15)&~(size_t)15;
}

static void*block_data(struct block*b){
	return (uint8_t*)b+BLOCK_HEADER;
}

static struct block*block_of(void*ptr){
	return (struct block*)((uint8_t*)ptr-BLOCK_HEADER);
}

static void arena_coalesce(void){
	struct block*b;
	for(b=blocks;b;b=b->next){
		if(b->used)continue;
		while(b->next&&!b->next->used&&
			(uint8_t*)b+b->size==(uint8_t*)b->next){
			struct block*next=b->next;
			b->size+=next->size;
			b->next=next->next;
		}
	}
}

static void arena_reset(void){
	blocks=(struct block*)arena.bytes;
	blocks->size=WAMR_HEAP_LIMIT;
	blocks->next=NULL;
	blocks->used=false;
	heap_used_reset();
}

static void*slice_alloc(mem_alloc_usage_t usage,unsigned int size){
	struct block*b,*next;
	size_t need;
	if(usage==Alloc_For_LinearMemory&&size>WAMR_MEMORY_LIMIT)return NULL;
	if((size_t)size>WAMR_HEAP_LIMIT)return NULL;
	need=align_block((size_t)size+BLOCK_HEADER);
	if(need<BLOCK_HEADER)return NULL;
	for(b=blocks;b;b=b->next){
		if(b->used||b->size<need)continue;
		if(b->size-need>=BLOCK_HEADER+16){
			next=(struct block*)((uint8_t*)b+need);
			next->size=b->size-need;
			next->used=false;
			next->next=b->next;
			b->size=need;
			b->next=next;
		}
		b->used=true;
		heap_used_add(b->size);
		return block_data(b);
	}
	return NULL;
}

static void slice_release(mem_alloc_usage_t usage,void*ptr){
	struct block*b;
	(void)usage;
	if(!ptr)return;
	b=block_of(ptr);
	b->used=false;heap_used_sub(b->size);
	arena_coalesce();
}

static void*slice_realloc(mem_alloc_usage_t usage,bool mapped,void*ptr,unsigned int size){
	struct block*b,*next,*q;
	size_t old,total;
	if(!ptr)return slice_alloc(usage,size);
	if(mapped||(usage==Alloc_For_LinearMemory&&size>WAMR_MEMORY_LIMIT)||
		(size_t)size>WAMR_HEAP_LIMIT)return NULL;
	b=block_of(ptr);old=b->size;
	if(size==0){
		slice_release(usage,ptr);
		return NULL;
	}
	total=align_block((size_t)size+BLOCK_HEADER);
	if(total<BLOCK_HEADER)return NULL;
	if(total<=old){
		if(old-total>=BLOCK_HEADER+16){
			next=(struct block*)((uint8_t*)b+total);
			next->size=old-total;
			next->used=false;
			next->next=b->next;
			b->next=next;
			b->size=total;
			heap_used_sub(old-total);
			arena_coalesce();
		}
		return block_data(b);
	}
	next=b->next;
	if(next&&!next->used&&old+next->size>=total){
		size_t take=total-old;
		if(next->size-take>=BLOCK_HEADER+16){
			q=(struct block*)((uint8_t*)next+take);
			q->size=next->size-take;
			q->used=false;
			q->next=next->next;
			b->next=q;
			b->size=total;
			heap_used_add(take);
		}else{
			b->size=old+next->size;
			b->next=next->next;
			heap_used_add(next->size);
		}
		arena_coalesce();
		return block_data(b);
	}
	if(!(q=slice_alloc(usage,size)))return NULL;
	memcpy(q,block_data(b),old-BLOCK_HEADER);
	slice_release(usage,ptr);
	return q;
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

static bool skip_bytes(struct cursor*c,size_t n){
	if(n>(size_t)(c->end-c->p))return false;
	c->p+=n;return true;
}

static bool skip_leb(struct cursor*c,unsigned int max){
	for(unsigned int i=0;i<max;i++){
		if(c->p>=c->end)return false;
		if(!(*c->p++&0x80))return true;
	}
	return false;
}

static bool read_name(struct cursor*c,const uint8_t**name,uint32_t*len){
	if(!read_u32(c,len)||*len>(size_t)(c->end-c->p))return false;
	if(name)*name=c->p;
	c->p+=*len;return true;
}

static bool name_is(const uint8_t*p,uint32_t len,const char*name){
	return len==strlen(name)&&!memcmp(p,name,len);
}

static bool valtype(uint8_t type){
	switch(type){
	case 0x7f:case 0x7e:case 0x7d:case 0x7c:case 0x7b:case 0x70:case 0x6f:
		return true;
	default:return false;
	}
}

static bool limits(struct cursor*c,bool memory,uint32_t*initial){
	uint32_t flags,maximum;
	if(!read_u32(c,&flags)||flags>1||!read_u32(c,initial))return false;
	if(memory&&*initial>WAMR_MEMORY_LIMIT/65536)return false;
	if(flags&&(!read_u32(c,&maximum)||maximum<*initial))return false;
	return true;
}

static bool const_expr(struct cursor*c){
	while(c->p<c->end){
		uint32_t index;
		uint8_t op=*c->p++;
		switch(op){
		case 0x0b:return true;
		case 0x41:if(!skip_leb(c,5))return false;break;
		case 0x42:if(!skip_leb(c,10))return false;break;
		case 0x43:if(!skip_bytes(c,4))return false;break;
		case 0x44:if(!skip_bytes(c,8))return false;break;
		case 0x23:case 0xd2:if(!read_u32(c,&index))return false;break;
		case 0xd0:if(!skip_leb(c,5))return false;break;
		case 0x6a:case 0x6b:case 0x6c:case 0x7c:case 0x7d:case 0x7e:break;
		default:return false;
		}
	}
	return false;
}

static bool function_indices(struct cursor*c){
	uint32_t count,index;
	if(!read_u32(c,&count)||count>(size_t)(c->end-c->p))return false;
	while(count--)if(!read_u32(c,&index))return false;
	return true;
}

static bool expression_vector(struct cursor*c){
	uint32_t count;
	if(!read_u32(c,&count)||count>(size_t)(c->end-c->p))return false;
	while(count--)if(!const_expr(c))return false;
	return true;
}

static bool table_type(struct cursor*c){
	uint32_t initial;
	if(c->p>=c->end||!valtype(*c->p++))return false;
	return limits(c,false,&initial);
}

static bool parse_elements(struct cursor*c){
	uint32_t count,flags,index;
	if(!read_u32(c,&count))return false;
	while(count--){
		if(!read_u32(c,&flags))return false;
		switch(flags){
		case 0:if(!const_expr(c)||!function_indices(c))return false;break;
		case 1:if(c->p>=c->end||*c->p++!=0||!function_indices(c))return false;break;
		case 2:
			if(!read_u32(c,&index)||!const_expr(c)||c->p>=c->end||
				*c->p++!=0||!function_indices(c))return false;
			break;
		case 3:if(c->p>=c->end||*c->p++!=0||!function_indices(c))return false;break;
		case 4:if(!const_expr(c)||!expression_vector(c))return false;break;
		case 5:if(c->p>=c->end||!valtype(*c->p++)||!expression_vector(c))return false;break;
		case 6:
			if(!read_u32(c,&index)||!const_expr(c)||c->p>=c->end||
				!valtype(*c->p++)||!expression_vector(c))return false;
			break;
		case 7:if(c->p>=c->end||!valtype(*c->p++)||!expression_vector(c))return false;break;
		default:return false;
		}
	}
	return true;
}

static bool parse_data(struct cursor*c,uint32_t memories){
	uint32_t count,flags,index,size;
	if(!read_u32(c,&count))return false;
	while(count--){
		if(!read_u32(c,&flags))return false;
		switch(flags){
		case 0:
			if(!const_expr(c)||!read_u32(c,&size)||!skip_bytes(c,size))return false;
			break;
		case 1:
			if(!read_u32(c,&size)||!skip_bytes(c,size))return false;
			break;
		case 2:
			if(!read_u32(c,&index)||index>=memories||!const_expr(c)||
				!read_u32(c,&size)||!skip_bytes(c,size))return false;
			break;
		default:return false;
		}
	}
	return true;
}

static int section_rank(uint8_t id){
	if(id==12)return 10;
	if(id==10)return 11;
	if(id==11)return 12;
	return id;
}

/* Validate container structure and reject automatic entries before loading. */
static bool preflight(const uint8_t*p,size_t len){
	struct cursor c={p+8,p+len};
	uint32_t types=0,functions=0,tables=0,memories=0,globals=0;
	uint32_t section_counts[13]={0};
	int rank=0;
	if(memcmp(p,"\0asm\1\0\0\0",8))return false;
	while(c.p<c.end){
		uint8_t id=*c.p++;
		uint32_t size,count,index,n;
		struct cursor section;
		if(!read_u32(&c,&size)||size>(size_t)(c.end-c.p))return false;
		section.p=c.p;section.end=c.p+size;c.p+=size;
		if(id>12)return false;
		if(id){
			if(section_counts[id]++||section_rank(id)<=rank)return false;
			rank=section_rank(id);
		}
		switch(id){
		case 0:
			if(!read_name(&section,NULL,&n))return false;
			section.p=section.end;
			break;
		case 1:
			if(!read_u32(&section,&types)||types>(size_t)(section.end-section.p)/3)return false;
			for(count=0;count<types;count++){
				uint32_t params,results;
				if(section.p>=section.end||*section.p++!=0x60||
					!read_u32(&section,&params)||params>(size_t)(section.end-section.p))return false;
				while(params--)if(section.p>=section.end||!valtype(*section.p++))return false;
				if(!read_u32(&section,&results)||results>(size_t)(section.end-section.p))return false;
				while(results--)if(section.p>=section.end||!valtype(*section.p++))return false;
			}
			break;
		case 2:
			if(!read_u32(&section,&count)||count)return false;
			break;
		case 3:
			if(!read_u32(&section,&functions)||functions>(size_t)(section.end-section.p))return false;
			for(count=0;count<functions;count++)
				if(!read_u32(&section,&index)||index>=types)return false;
			break;
		case 4:
			if(!read_u32(&section,&tables))return false;
			for(count=0;count<tables;count++)if(!table_type(&section))return false;
			break;
		case 5:
			if(!read_u32(&section,&memories)||memories>1)return false;
			for(count=0;count<memories;count++){
				uint32_t initial;
				if(!limits(&section,true,&initial))return false;
			}
			break;
		case 6:
			if(!read_u32(&section,&globals))return false;
			for(count=0;count<globals;count++){
				if(section.p>=section.end||!valtype(*section.p++)||
					section.p>=section.end||*section.p++>1||!const_expr(&section))return false;
			}
			break;
		case 7:
			if(!read_u32(&section,&count))return false;
			while(count--){
				const uint8_t*name;
				uint8_t kind;
				if(!read_name(&section,&name,&n)||section.p>=section.end)return false;
				if(memchr(name,0,n)||name_is(name,n,"__post_instantiate")||
					name_is(name,n,"__wasm_call_ctors")||
					name_is(name,n,"_initialize"))return false;
				kind=*section.p++;
				if(kind>3)return false;
				if(!read_u32(&section,&index))return false;
				if((kind==0&&index>=functions)||(kind==1&&index>=tables)||
					(kind==2&&index>=memories)||(kind==3&&index>=globals))return false;
			}
			break;
		case 8:
			return false;
		case 9:
			if(!parse_elements(&section))return false;
			break;
		case 10:
			if(!read_u32(&section,&count)||count!=functions)return false;
			while(count--){
				uint32_t locals,body_size;
				struct cursor body;
				if(!read_u32(&section,&body_size)||body_size>(size_t)(section.end-section.p))return false;
				body.p=section.p;body.end=section.p+body_size;section.p+=body_size;
				if(!read_u32(&body,&locals)||locals>(size_t)(body.end-body.p)/2)return false;
				while(locals--){
					uint32_t number;
					if(!read_u32(&body,&number)||body.p>=body.end||!valtype(*body.p++))return false;
				}
				if(body.p>=body.end||body.end[-1]!=0x0b)return false;
			}
			break;
		case 11:
			if(!parse_data(&section,memories))return false;
			break;
		case 12:
			if(!read_u32(&section,&count))return false;
			break;
		}
		if(section.p!=section.end)return false;
	}
	return true;
}

void wamr_slice_free(struct wamr_slice*s){
	if(!s)return;
	pthread_mutex_lock(&arena_lock);
	while(s->running)pthread_cond_wait(&arena_cond,&arena_lock);
	if(s->env)wasm_runtime_destroy_exec_env(s->env);
	if(s->instance)wasm_runtime_deinstantiate(s->instance);
	if(s->module)wasm_runtime_unload(s->module);
	if(s->initialized)wasm_runtime_destroy();
	slice_release(Alloc_For_Runtime,s->bytes);
	slice_release(Alloc_For_Runtime,s);
	active=false;
	pthread_mutex_unlock(&arena_lock);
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
	errno=0;
	pthread_mutex_lock(&arena_lock);
	if(active){
		pthread_mutex_unlock(&arena_lock);
		errno=EBUSY;
		snprintf(error,WAMR_ERROR_SIZE,"WASM engine is owned by another thread");
		return NULL;
	}
	if(!data||len<8||len>WAMR_MODULE_LIMIT||!preflight(data,len)){
		pthread_mutex_unlock(&arena_lock);
		snprintf(error,WAMR_ERROR_SIZE,"unsupported or malformed WASM module");
		return NULL;
	}
	arena_reset();
	s=slice_alloc(Alloc_For_Runtime,sizeof(*s));
	if(!s){
		pthread_mutex_unlock(&arena_lock);
		snprintf(error,WAMR_ERROR_SIZE,"WASM allocation limit or failure");
		return NULL;
	}
	memset(s,0,sizeof(*s));s->owner=pthread_self();active=true;
	pthread_mutex_unlock(&arena_lock);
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
	uint64_t start,cpu_start,elapsed,cpu;
	int call_ok=0,rc=-1;
	if(!s){
		snprintf(error,WAMR_ERROR_SIZE,"WASM entry already used or unavailable");
		return -1;
	}
	pthread_mutex_lock(&arena_lock);
	if(!active){
		pthread_mutex_unlock(&arena_lock);
		snprintf(error,WAMR_ERROR_SIZE,"WASM entry already used or unavailable");
		return -1;
	}
	if(!pthread_equal(s->owner,pthread_self())){
		pthread_mutex_unlock(&arena_lock);
		errno=EBUSY;
		snprintf(error,WAMR_ERROR_SIZE,"WASM engine is owned by another thread");
		return -1;
	}
	if(s->ran){
		pthread_mutex_unlock(&arena_lock);
		snprintf(error,WAMR_ERROR_SIZE,"WASM entry already used or unavailable");
		return -1;
	}
	s->running=s->ran=true;
	pthread_cond_broadcast(&arena_cond);
	pthread_mutex_unlock(&arena_lock);
	wasm_runtime_set_instruction_count_limit(s->env,WAMR_FUEL_LIMIT);
	deadline_hit=false;
	__atomic_store_n(&deadline_armed,1,__ATOMIC_RELEASE);
	if(pthread_create(&deadline.thread,NULL,deadline_watch,s->instance)){
		__atomic_store_n(&deadline_armed,0,__ATOMIC_RELEASE);
		snprintf(error,WAMR_ERROR_SIZE,"WASM deadline setup failed");
		goto out;
	}
	start=clock_us(CLOCK_MONOTONIC);
	cpu_start=clock_us(CLOCK_THREAD_CPUTIME_ID);
	call_ok=wasm_runtime_call_wasm(s->env,s->entry,0,&result);
	__atomic_store_n(&deadline_armed,0,__ATOMIC_RELEASE);
	pthread_join(deadline.thread,NULL);
	elapsed=clock_us(CLOCK_MONOTONIC)-start;
	cpu=clock_us(CLOCK_THREAD_CPUTIME_ID)-cpu_start;
	if(deadline_hit||elapsed>=(uint64_t)WAMR_DEADLINE_MS*1000||
		cpu>=(uint64_t)WAMR_DEADLINE_MS*1000){
		snprintf(error,WAMR_ERROR_SIZE,"WASM execution deadline exceeded");
		goto out;
	}
	if(!call_ok){
		exception=wasm_runtime_get_exception(s->instance);
		snprintf(error,WAMR_ERROR_SIZE,"%s",exception?exception:"WASM trap");
		goto out;
	}
	if(result){
		snprintf(error,WAMR_ERROR_SIZE,"WASM script_main returned %d",(int32_t)result);
		goto out;
	}
	error[0]=0;
	rc=0;
out:
	pthread_mutex_lock(&arena_lock);
	s->running=false;
	pthread_cond_broadcast(&arena_cond);
	pthread_mutex_unlock(&arena_lock);
	return rc;
}
