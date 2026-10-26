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
#include<stdio.h>
#include<context.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>
#include<kernel/core/debugging.h>

__attribute__((noinline)) int stack_backtrace(
	int skip,
	uintn_t*buffer,
	size_t size
){
	cpu_context ctx={.arch=ARCH_ARM64};
	ctx.arm64.fp=(uintn_t)__builtin_frame_address(0);
	ctx.arm64.lr=(uintn_t)__builtin_return_address(0);
	asm volatile("mov %0, sp":"=r"(ctx.arm64.sp));
	return stack_backtrace_context(&ctx,skip,buffer,size);
}

static bool stack_bounds(uintn_t sp,void*base,size_t len,uintn_t*low,uintn_t*high){
	uintn_t start=(uintn_t)base;
	if(!base||len>UINTN_MAX-start||sp<start||sp>=start+len)return false;
	*low=sp,*high=start+len;
	return true;
}

static int backtrace_context(
	cpu_context*ctx,
	int skip,
	uintn_t*buffer,
	size_t size,
	const char**stop
){
	size_t cnt=0,depth=0,capacity=STACK_BACKTRACE_MAX;
	uintn_t low=0,high=0;
	const char*reason="frame limit";
	if(unlikely(!ctx))ERET(EINVAL);
	if(unlikely(ctx->arch!=ARCH_ARM64))ERET(EINVAL);
	if(buffer){
		if(unlikely(size<=0))ERET(EINVAL);
		if(unlikely((size%sizeof(uintn_t))!=0))ERET(EINVAL);
		memzero(buffer,size);
		capacity=MIN(capacity,size/sizeof(uintn_t));
	}
	if(skip>0)skip--;
	else{
		if(buffer)buffer[cnt]=ctx->arm64.lr;
		cnt++;
	}
	task*t=task_current();
	cpu*c=cpu_get_current();
	uintn_t sp=ctx->arm64.sp,fp=ctx->arm64.fp;
	if(!(
		(t&&stack_bounds(sp,t->stack,t->stack_len,&low,&high))||
		(c&&stack_bounds(sp,c->stack_virt_mem,c->stack_size,&low,&high))||
		stack_bounds(sp,setupstack_start,setupstack_end-setupstack_start,&low,&high)
	)){
		reason="unknown stack bounds";
		goto done;
	}
	for(;depth<STACK_BACKTRACE_MAX;depth++){
		if(!fp){reason="end of stack";break;}
		if(fp&15){reason="unaligned frame pointer";break;}
		if(fp<low||fp>=high||high-fp<sizeof(stack_frame)){
			reason="frame outside current stack";
			break;
		}
		if(cnt>=capacity)break;
		if(!platform_valid_address(fp,sizeof(stack_frame),S_IROTH)){
			reason="unreadable frame";
			break;
		}
		stack_frame frame=*(stack_frame*)fp;
		if(!frame.addr.val){reason="end of stack";break;}
		if(depth||frame.addr.val!=ctx->arm64.lr){
			if(skip>0)skip--;
			else{
				if(buffer)buffer[cnt]=frame.addr.val;
				cnt++;
			}
		}
		if(frame.next.val&&frame.next.val<=fp){
			reason="frame pointer did not increase";
			break;
		}
		fp=frame.next.val;
	}
	done:
	if(stop)*stop=reason;
	errno=0;
	return (int)cnt;
}

int stack_backtrace_context(cpu_context*ctx,int skip,uintn_t*buffer,size_t size){
	int cnt=backtrace_context(ctx,skip,buffer,size,NULL);
	if(buffer)for(int i=0;i<cnt;i++)if(buffer[i]>=4)buffer[i]-=4;
	return cnt;
}

void arm64_exception_backtrace(log_level level,cpu_context*ctx){
	uintn_t bt[STACK_BACKTRACE_MAX];
	const char*stop="invalid context";
	kern_symbol sym;
	char buff[384],symbol[256];
	if(!ctx||ctx->arch!=ARCH_ARM64)return;
	bt[0]=ctx->arm64.elr;
	int cnt=backtrace_context(ctx,0,bt+1,sizeof(bt)-sizeof(*bt),&stop);
	log_print(level,"Stack backtrace:");
	for(int i=0;i<=cnt;i++){
		uintn_t addr=bt[i];
		const char*reg=i==0?"ELR ":i==1?"LR ":"";
		snprintf(symbol,sizeof(symbol),"unknown address");
		if(lookup_symbol_mem(i&&addr>=4?addr-4:addr,&sym))
			snprintf(symbol,sizeof(symbol),"%s+0x%"FMT_H32,sym.name,sym.req_off);
		snprintf(buff,sizeof(buff),"  #%d %s0x%"FMT_HN" %s",i,reg,addr,symbol);
		log_print(level,buff);
	}
	snprintf(buff,sizeof(buff),"  Backtrace stopped: %s",stop);
	log_print(level,buff);
}
