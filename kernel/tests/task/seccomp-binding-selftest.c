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
#include<kernel/soc/cpu.h>
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<irqflags.h>
#include<platform.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include"../../security/seccomp/seccomp-private.h"

extern void trap_handler(exception_type type,cpu_context*ctx);

/* Far above any run of preemptions, far below one resume per trapped call. */
#define FAST_RETURN_RESUME_MAX 8

typedef struct fast_return_irq_fixture{
	wait_queue wait;
	completion resume_done;
	bool triggered,woke,resume_triggered,resume_woke;
	uint64_t triggered_ms,woke_ms;
}fast_return_irq_fixture;

typedef struct binding_probe{
	exec_binding binding;
	unsigned fast,service,resume;
	bool foreign,decline;
	fast_return_irq_fixture*fixture;
}binding_probe;

static fast_return_irq_fixture*fast_return_irq_active;

void seccomp_fast_return_test_hook(void){
	fast_return_irq_fixture*f=fast_return_irq_active;
	if(!f||f->triggered)return;
	f->triggered=true;
	f->triggered_ms=timer_read_milliseconds();
	/* Model the tail of an IRQ that wakes a higher-priority waiter. */
	wait_queue_wake_one(&f->wait);
	sched_request_resched();
}

static int fast_return_irq_worker(void*arg){
	fast_return_irq_fixture*f=arg;
	if(wait_queue_wait(&f->wait))return EIO;
	f->woke_ms=timer_read_milliseconds();
	f->woke=true;
	if(selftest_wait_completion(&f->resume_done))return EIO;
	f->resume_woke=true;
	return 0;
}

static int fast_return_irq_test(void);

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
	binding_probe*probe=(binding_probe*)binding;
	(void)owner;
	probe->resume++;
	if(!probe->foreign)return;
	ctx->arm64.x0=0;
	ctx->arm64.elr=0x987600;
	/* An earlier preemption also resumes: only one after the IRQ wakeup counts, even before the worker waits. */
	if(probe->fixture&&probe->fixture->triggered&&!probe->fixture->resume_triggered){
		probe->fixture->resume_triggered=true;
		complete(&probe->fixture->resume_done);
		sched_request_resched();
	}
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
		/* Preemption on the way out resumes again, so a resumed return has no exact count. */
		bool resumed=probe.resume>=1&&probe.resume<=FAST_RETURN_RESUME_MAX;
		if(mode<2)ok=ctx->arm64.x0==(uint64_t)-EACCES&&
			ctx->arm64.elr==0x123400&&!probe.fast&&!probe.service&&!probe.resume;
		else if(mode==2)ok=ctx->arm64.x0==0&&probe.fast==1&&
			probe.service==(immediates[i]!=0x8001)&&
			(immediates[i]==0x8001?!probe.resume:resumed)&&
			ctx->arm64.elr==(immediates[i]==0x8001?0x123400:0x987600)&&
			(immediates[i]!=0x8001||result==SYSCALL_FAST);
		else if(mode==3)ok=ctx->arm64.x0==pid&&ctx->arm64.elr==0x123400&&
			!probe.fast&&!probe.service&&resumed;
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
	if(!failed)failed=fast_return_irq_test()!=0;
	log_info("seccomp binding self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

/*
 * A fast trap has no resume callback when it has no work.  It still has to
 * leave the return path with IRQs masked: otherwise a wakeup IRQ can set
 * need_resched after the last check and be lost while the frame is restored.
 */
static int fast_return_irq_test(void){
	binding_probe probe={0};
	task*t=task_current();
	exec_binding*saved=t?t->exec_binding:NULL;
	struct seccomp_filter*saved_seccomp=t?
		__atomic_load_n(&t->seccomp,__ATOMIC_ACQUIRE):NULL;
	fast_return_irq_fixture fixture={
		.wait=wait_queue_initiator("seccomp-fast-return"),
		.resume_done=completion_initiator("seccomp-fast-resume")
	};
	task*worker=NULL;
	cpu_context ctx={0};
	bool masked,ok=false,started=false;
	int code=EIO,binding=-1;
	if(!t||task_get_cpu_binding(t,&binding))return ENODEV;
	probe.binding.ops=&(const exec_binding_ops){
		.owns_syscall=owns_syscall,.fast_trap=fast_trap,
		.syscall=service,.resume=resume,
	};
	probe.foreign=true;
	probe.fixture=&fixture;
	worker=task_create_kernel_ex("seccomp-fast-wakeup",fast_return_irq_worker,
		&fixture,TASK_PRIORITY_HIGHEST,false);
	if(!worker)return ENOMEM;
	/* One CPU for both: the woken worker runs before the return it preempts. */
	int cpu_index=(int)cpu_get_current()->index;
	if(task_bind_cpu(t,cpu_index)||task_bind_cpu(worker,cpu_index)||task_start(worker))goto out;
	task_yield();
	started=true;
	selftest_wait_while_state(worker->state!=TASK_SLEEP,
		"fast wake worker state=%d",worker->state){
		task_yield();
	}
	t->exec_binding=&probe.binding;
	__atomic_store_n(&t->seccomp,NULL,__ATOMIC_RELEASE);
	ctx.arch=ARCH_ARM64;
	ctx.arm64.esr=((uint64_t)ESR_EC_SVC_AARCH64<<26)|0x8001;
	ctx.arm64.x8=SYS_getpid;
	ctx.arm64.elr=0x123400;
	for(unsigned i=0;i<64;i++){
		ctx.arm64.elr+=4;
		if(i==63)fast_return_irq_active=&fixture;
		arch_local_irq_enable();
		trap_handler(EXC_SYNC_AARCH64,&ctx);
		fast_return_irq_active=NULL;
	}
	masked=arch_irqs_disabled();
	arch_local_irq_enable();
	ok=masked&&fixture.triggered&&fixture.woke&&fixture.resume_woke&&
		fixture.woke_ms-fixture.triggered_ms<=1000U/SCHED_TICK_HZ;
	/* Any preemption on the way out resumes once more: at least the two handoffs, never once per trap. */
	if(!ok||probe.fast!=64||probe.service||probe.resume<2||probe.resume>FAST_RETURN_RESUME_MAX){
		log_error("FAIL: fast syscall return mask=%u calls=%u/%u/%u triggered=%u woke=%u resume_woke=%u latency=%"FMT_U64"ms",
			masked,probe.fast,probe.service,probe.resume,fixture.triggered,fixture.woke,fixture.resume_woke,
			fixture.woke?fixture.woke_ms-fixture.triggered_ms:0);
		ok=false;
		goto out;
	}
	log_info("fast syscall IRQ handoff: wake=%"FMT_U64"ms within %u ms tick",
		fixture.woke_ms-fixture.triggered_ms,1000U/SCHED_TICK_HZ);
out:
	fast_return_irq_active=NULL;
	t->exec_binding=saved;
	__atomic_store_n(&t->seccomp,saved_seccomp,__ATOMIC_RELEASE);
	if(started){
		if(!fixture.woke)wait_queue_wake_one(&fixture.wait);
		if(!fixture.resume_woke)complete(&fixture.resume_done);
		code=task_join(worker,NULL);
	}else if(worker)task_free(worker);
	(void)task_bind_cpu(t,binding);
	return ok?code:EIO;
}

REGISTER_DRIVER_SELFTEST(seccomp_binding,"seccomp-binding","filtered foreign SVC dispatch and return",run,SELFTEST_DEFAULT);
