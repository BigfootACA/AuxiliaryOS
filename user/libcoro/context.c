/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro.h>
#include<errno.h>
#include<netdb.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/auxv.h>
#include<syscall.h>
#include"context.h"

void __coro_switch(coro_frame*from,coro_frame*to){
	from->error=errno;
	from->h_error=h_errno;
	errno=to->error;
	h_errno=to->h_error;
	__coro_context_switch(&from->context,&to->context);
}

int coro_supported(void){
#if defined(__CET__)&&(__CET__&2)
	errno=ENOTSUP;
	return -1;
#elif defined(__x86_64__)
	unsigned long status=0;
	long r=syscall(244,0x5005,(uintptr_t)&status,0,0,0,0);
	if((r==0&&(status&1))||(r<0&&r!=-EINVAL&&r!=-ENOSYS)){
		errno=ENOTSUP;
		return -1;
	}
#endif
#if defined(__has_feature)
#if __has_feature(shadow_call_stack)
	errno=ENOTSUP;
	return -1;
#endif
#endif
	return 0;
}

int __coro_stack_create(coro_stack*stack,size_t size){
	size_t page=getauxval(AT_PAGESZ);
	void*map;
	int saved;
	memset(stack,0,sizeof(*stack));
	if(!page||page&(page-1)||size<CORO_STACK_MIN||size>CORO_STACK_MAX||
		size>SIZE_MAX-3*page){errno=EINVAL;return -1;}
	size=(size+page-1)&~(page-1);
	if((map=mmap(NULL,size+2*page,PROT_NONE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0))==MAP_FAILED)return -1;
	if(mprotect((char*)map+page,size,PROT_READ|PROT_WRITE)<0){
		saved=errno;
		munmap(map,size+2*page);
		errno=saved;
		return -1;
	}
	stack->mapping=map;
	stack->length=size+2*page;
	stack->base=(char*)map+page;
	stack->size=size;
	return 0;
}

void __coro_stack_destroy(coro_stack*stack){
	if(stack->mapping)munmap(stack->mapping,stack->length);
	memset(stack,0,sizeof(*stack));
}

void __coro_context_init(coro_context*ctx,coro_stack*stack,
	void(*entry)(void*),void*arg
){
	uintptr_t top=(uintptr_t)stack->base+stack->size;
	memset(ctx,0,sizeof(*ctx));
#if defined(__aarch64__)
	ctx->x[0]=(uintptr_t)entry;
	ctx->x[1]=(uintptr_t)arg;
	ctx->x[11]=(uintptr_t)__coro_bootstrap;
	ctx->sp=top&~(uintptr_t)15;
	__asm__ volatile("mrs %0,fpcr":"=r"(ctx->fpcr));
	__asm__ volatile("mrs %0,fpsr":"=r"(ctx->fpsr));
#elif defined(__arm__)
	ctx->r[0]=(uintptr_t)entry;
	ctx->r[1]=(uintptr_t)arg;
	ctx->sp=top&~(uintptr_t)7;
	ctx->lr=(uintptr_t)__coro_bootstrap;
#ifdef __ARM_FP
	__asm__ volatile("vmrs %0,fpscr":"=r"(ctx->fpscr));
#endif
#elif defined(__x86_64__)
	ctx->gpr[2]=(uintptr_t)entry;
	ctx->gpr[3]=(uintptr_t)arg;
	ctx->sp=(top&~(uintptr_t)15)-16;
	*(uintptr_t*)ctx->sp=(uintptr_t)__coro_bootstrap;
	__asm__ volatile("stmxcsr %0":"=m"(ctx->mxcsr));
	__asm__ volatile("fnstenv %0\n\tfldenv %0":"=m"(ctx->x87));
#else
	ctx->s[0]=(uintptr_t)entry;
	ctx->s[1]=(uintptr_t)arg;
	ctx->sp=top&~(uintptr_t)15;
	ctx->ra=(uintptr_t)__coro_bootstrap;
#ifdef __riscv_flen
	__asm__ volatile("frcsr %0":"=r"(ctx->fcsr));
#endif
#endif
}
