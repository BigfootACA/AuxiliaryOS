/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel debugging functions
 *
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<limits.h>
#include<platform.h>
#include<context.h>
#include<kernel/kernel.h>
#include<kernel/context.h>
#include<kernel/debugging.h>

bool platform_valid_address(
	uintn_t addr,
	size_t len,
	mode_t mode cdecl_attr_unused
){
	uintn_t max=1UL<<sizeof(uint32_t);
	return addr<max&&addr+len<max;
}

typedef struct stack_frame stack_frame;
struct stack_frame{
	union{
		void*ptr;
		uintn_t val;
		stack_frame*frame;
	}next;
	union{
		void*ptr;
		uintn_t val;
	}addr;
};

int stack_backtrace(
	int skip,
	uintn_t*buffer,
	size_t size
){
	cpu_context ctx={.arch=ARCH_ARM};
	asm volatile("mov %0, fp":"=rm"(ctx.arm.fp));
	asm volatile("mov %0, lr":"=rm"(ctx.arm.lr));
	return stack_backtrace_context(&ctx,skip+1,buffer,size);
}

int stack_backtrace_context(
	cpu_context*ctx,
	int skip,
	uintn_t*buffer,
	size_t size
){
	size_t i=0,cnt=0;
	if(!ctx||ctx->arch!=ARCH_ARM)ERET(EINVAL);
	if(buffer){
		if(size<=0||(size%sizeof(uintn_t))!=0)ERET(EINVAL);
		memzero(buffer,size);
	}
	stack_frame*frame=(void*)ctx->arm.fp,xf;
	if(!valid_address((uintn_t)frame,sizeof(stack_frame),S_IROTH))return 0;
	if(frame->addr.val!=ctx->arm.lr){
		xf.next.val=ctx->arm.fp;
		xf.addr.val=ctx->arm.lr;
		frame=&xf;
	}
	do{
		(void)skip;
		//if(skip--<=0){
			if(buffer&&i<(size/sizeof(uintn_t))-1)
				buffer[i++]=frame->addr.val;
			cnt++;
		//}
		frame=frame->next.frame;
	}while(valid_address((uintn_t)frame,sizeof(stack_frame),S_IROTH));
	errno=0;
	return (int)cnt;
}
