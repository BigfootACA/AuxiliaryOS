/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "seccomp-binding-test"
#include<assert.h>
#include<asm.h>
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include<exception.h>
#include<reference/esr.h>
#include<kernel/security/seccomp.h>
#include<kernel/task/exec.h>
#include<kernel/task/syscall.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include"../../security/seccomp/seccomp-private.h"

extern void trap_handler(exception_type type,cpu_context*ctx);

typedef struct binding_probe{
	exec_binding binding;
	unsigned fast,service,resume;
	bool foreign,decline;
}binding_probe;

static bool owns_syscall(const exec_binding*binding,const task*owner,const cpu_context*ctx){
	(void)owner;(void)ctx;
	return ((const binding_probe*)binding)->foreign;
}

static exec_fast_result fast_trap(exec_binding*binding,task*owner,cpu_context*ctx){
	(void)owner;
	binding_probe*probe=(binding_probe*)binding;
	probe->fast++;
	if(!probe->foreign||probe->decline)return EXEC_FAST_NONE;
	if((ctx->arm64.esr&UINT16_MAX)!=0x8001)return EXEC_FAST_NONE;
	ctx->arm64.x0=0;
	return EXEC_FAST_DONE;
}

static bool service(exec_binding*binding,task*owner,cpu_context*ctx){
	(void)owner;
	binding_probe*probe=(binding_probe*)binding;
	probe->service++;
	if(!probe->foreign||probe->decline)return false;
	ctx->arm64.x0=0;
	return true;
}

static void resume(exec_binding*binding,task*owner,cpu_context*ctx){
	(void)owner;
	((binding_probe*)binding)->resume++;
	if(!((binding_probe*)binding)->foreign)return;
	ctx->arm64.x0=0;
	ctx->arm64.elr=0x987600;
}

static int run(void){
	static const exec_binding_ops ops={.owns_syscall=owns_syscall,.fast_trap=fast_trap,.syscall=service,.resume=resume};
	binding_probe probe={.binding={.ops=&ops}};
	task*t=task_current();
	struct seccomp_filter*saved=__atomic_load_n(&t->seccomp,__ATOMIC_ACQUIRE);
	exec_binding*binding=t->exec_binding;
	struct seccomp_filter*filter=calloc(1,sizeof(*filter)+4*sizeof(*filter->insns));
	if(!filter)return ENOMEM;
	filter->len=4;
	filter->insns[0]=(struct sock_filter){BPF_LD|BPF_W|BPF_ABS,0,0,0};
	filter->insns[1]=(struct sock_filter){BPF_JMP|BPF_JEQ|BPF_K,0,1,UINT32_MAX};
	filter->insns[2]=(struct sock_filter){BPF_RET|BPF_K,0,0,SECCOMP_RET_ERRNO|EACCES};
	filter->insns[3]=(struct sock_filter){BPF_RET|BPF_K,0,0,SECCOMP_RET_ALLOW};
	unsigned passed=0,failed=0;
	uint64_t pid=(uint64_t)syscall_dispatch(SYS_getpid,0,0,0,0,0,0);
	t->exec_binding=&probe.binding;
	__atomic_store_n(&t->seccomp,filter,__ATOMIC_RELEASE);
	const unsigned immediates[]={0x8001,0xef10,0,1};
	for(unsigned mode=0;mode<5;mode++)
	for(unsigned i=0;i<ARRAY_SIZE(immediates);i++){
		probe.foreign=mode!=1&&mode!=3;
		probe.decline=mode==4;
		filter->insns[1].k=mode==0||mode==3?UINT32_MAX:SYS_getpid;
		probe.fast=probe.service=probe.resume=0;
		cpu_context*ctx=calloc(1,sizeof(*ctx));
		if(!ctx){failed++;break;}
		ctx->arch=ARCH_ARM64;
		ctx->arm64.esr=((uint64_t)ESR_EC_SVC_AARCH64<<26)|immediates[i];
		ctx->arm64.x8=SYS_getpid;
		ctx->arm64.elr=0x123400;
		syscall_result result=SYSCALL_NOT_HANDLED;
		/* Scheduler work may resume an allowed fast trap on the exit path. */
		if(mode==2&&immediates[i]==0x8001)result=syscall_handle(ctx);
		else trap_handler(EXC_SYNC_AARCH64,ctx);
		bool ok;
		if(mode<2)ok=ctx->arm64.x0==(uint64_t)-EACCES&&
			ctx->arm64.elr==0x123400&&!probe.fast&&!probe.service&&!probe.resume;
		else if(mode==2)ok=ctx->arm64.x0==0&&probe.fast==1&&
			probe.service==(immediates[i]!=0x8001)&&
			probe.resume==(immediates[i]!=0x8001)&&
			ctx->arm64.elr==(immediates[i]==0x8001?0x123400:0x987600)&&
			(immediates[i]!=0x8001||result==SYSCALL_FAST);
		else if(mode==3)ok=ctx->arm64.x0==pid&&ctx->arm64.elr==0x123400&&
			!probe.fast&&!probe.service&&probe.resume==1;
		else ok=ctx->arm64.x0==(uint64_t)-ENOSYS&&
			ctx->arm64.elr==0x123400&&probe.fast==1&&probe.service==1&&!probe.resume;
		if(ok)passed++;
		else failed++,log_error("FAIL: binding classification mode %u SVC %#x result %lld calls %u/%u/%u",
			mode,immediates[i],(long long)ctx->arm64.x0,probe.fast,probe.service,probe.resume);
		free(ctx);
	}
	t->exec_binding=binding;
	__atomic_store_n(&t->seccomp,saved,__ATOMIC_RELEASE);
	free(filter);
	log_info("seccomp binding self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(seccomp_binding,"seccomp-binding","filtered foreign SVC dispatch and return",run,SELFTEST_DEFAULT);
