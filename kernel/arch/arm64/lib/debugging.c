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
#include<context.h>
#include<kernel/task/context.h>
#include<kernel/core/debugging.h>

int stack_backtrace(
	int skip,
	uintn_t*buffer,
	size_t size
){
	cpu_context ctx={.arch=ARCH_ARM64};
	asm volatile("mov %0, x29":"=rm"(ctx.arm64.fp));
	asm volatile("mov %0, x30":"=rm"(ctx.arm64.lr));
	return stack_backtrace_context(&ctx,skip+1,buffer,size);
}

int stack_backtrace_context(
	cpu_context*ctx,
	int skip,
	uintn_t*buffer,
	size_t size
){
	size_t i=0,cnt=1;
	if(unlikely(!ctx))ERET(EINVAL);
	if(unlikely(ctx->arch!=ARCH_ARM64))ERET(EINVAL);
	if(buffer){
		if(unlikely(size<=0))ERET(EINVAL);
		if(unlikely((size%sizeof(uintn_t))!=0))ERET(EINVAL);
		memzero(buffer,size);
	}
	stack_frame*frame=(void*)ctx->arm64.fp,xf;
	if(unlikely(!valid_address(
		(uintn_t)frame,
		sizeof(stack_frame),
		S_IROTH
	)))return 0;
	if(frame->addr.val!=ctx->arm64.lr){
		xf.next.val=ctx->arm64.fp;
		xf.addr.val=ctx->arm64.lr;
		frame=&xf;
	}
	do{
		if(skip>0)skip--;
		if(skip<=0){
			if(buffer&&i<(size/sizeof(uintn_t))-1)
				buffer[i++]=frame->addr.val-4;
			cnt++;
		}
		frame=frame->next.frame;
	}while(valid_address(
		(uintn_t)frame,
		sizeof(stack_frame),
		S_IROTH
	));
	errno=0;
	return (int)cnt;
}
