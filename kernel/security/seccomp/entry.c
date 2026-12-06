/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<linux/audit.h>
#include<kernel/security/seccomp.h>
#include"seccomp-private.h"

bool seccomp_reject(task*t,cpu_context*ctx,bool binding_syscall){
	struct seccomp_data data={0};
	uint32_t result=SECCOMP_RET_ALLOW;
	struct seccomp_filter*filter=__atomic_load_n(&t->seccomp,__ATOMIC_ACQUIRE);
	if(!filter)return false;
#if defined(HAVE_cpu_context_aarch64)
	data.nr=(int32_t)ctx->arm64.x8;
	data.arch=AUDIT_ARCH_AARCH64;
	data.instruction_pointer=ctx->arm64.elr;
	for(unsigned i=0;i<6;i++)data.args[i]=ctx->arm64.gregs[i];
#elif defined(HAVE_cpu_context_arm)
	data.nr=(int32_t)ctx->arm.r7;
	data.arch=AUDIT_ARCH_ARM;
	data.instruction_pointer=ctx->arm.pc;
	for(unsigned i=0;i<6;i++)data.args[i]=ctx->arm.gregs[i];
#elif defined(HAVE_cpu_context_x86_64)
	data.nr=(int32_t)ctx->x86_64.rax;
	data.arch=AUDIT_ARCH_X86_64;
	data.instruction_pointer=ctx->x86_64.rip;
	data.args[0]=ctx->x86_64.rdi;data.args[1]=ctx->x86_64.rsi;
	data.args[2]=ctx->x86_64.rdx;data.args[3]=ctx->x86_64.r10;
	data.args[4]=ctx->x86_64.r8;data.args[5]=ctx->x86_64.r9;
#elif defined(HAVE_cpu_context_riscv)
	data.nr=(int32_t)ctx->riscv.gregs[17];
	data.arch=sizeof(uintn_t)==8?AUDIT_ARCH_RISCV64:AUDIT_ARCH_RISCV32;
	data.instruction_pointer=ctx->riscv.sepc;
	for(unsigned i=0;i<6;i++)data.args[i]=ctx->riscv.gregs[10+i];
#else
	(void)filter;
	result=SECCOMP_RET_ERRNO|EPERM;
#endif
	if(binding_syscall)data.nr=-1;
	for(;filter;filter=filter->prev){
		uint32_t action=seccomp_filter_run(filter,&data);
		if((int32_t)(action&SECCOMP_RET_ACTION_FULL)<(int32_t)(result&SECCOMP_RET_ACTION_FULL))result=action;
	}
	if((result&SECCOMP_RET_ACTION_FULL)==SECCOMP_RET_ALLOW)return false;
	unsigned error=result&SECCOMP_RET_DATA;
	if(error>4095)error=4095;
#if defined(HAVE_cpu_context_aarch64)
	ctx->arm64.x0=(uintn_t)-(intn_t)error;
#elif defined(HAVE_cpu_context_arm)
	ctx->arm.r0=(uintn_t)-(intn_t)error;
#elif defined(HAVE_cpu_context_x86_64)
	ctx->x86_64.rax=(uintn_t)-(intn_t)error;
#elif defined(HAVE_cpu_context_riscv)
	ctx->riscv.gregs[10]=(uintn_t)-(intn_t)error;
#endif
	return true;
}
