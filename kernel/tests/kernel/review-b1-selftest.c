/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/context.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/exec.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>
#include"../../task/user/user-private.h"
#include"../../task/sched/sched-private.h"
#if defined(HAVE_cpu_context_aarch64)
#include<asm.h>
#include<exception.h>
#include<reference/esr.h>
#endif

static bool check(bool good,const char*message){
	if(likely(good))return true;
	log_error("FAIL: %s",message);
	return false;
}

static int invalid_context_test(void){
	cpu_context ctx={0};
#if defined(HAVE_cpu_context_aarch64)
	ctx.arch=ARCH_ARM64;
	ctx.arm64.elr=VIRT_USER_START;
	ctx.arm64.sp=VIRT_USER_START-1;
#elif defined(HAVE_cpu_context_arm)
	ctx.arch=ARCH_ARM;
	ctx.arm.cpsr=ARM_CPSR_MODE_USR;
	ctx.arm.pc=VIRT_USER_START;
	ctx.arm.sp=VIRT_USER_START-1;
#elif defined(HAVE_cpu_context_x86_64)
	ctx.arch=ARCH_X86_64;
	ctx.x86_64.cs=0x23;
	ctx.x86_64.ss=0x1b;
	ctx.x86_64.rip=VIRT_USER_START;
	ctx.x86_64.rsp=VIRT_USER_START-1;
#elif defined(HAVE_cpu_context_riscv)
	ctx.arch=ARCH_RISCV64;
	ctx.riscv.pc=VIRT_USER_START;
	ctx.riscv.sp=VIRT_USER_START-1;
#else
	return ENOTSUP;
#endif
	if(!check(!user_context_is_valid(&ctx),
		"an out-of-range user SP is invalid"))return EIO;
#if defined(HAVE_cpu_context_aarch64)
	ctx.arm64.sp=VIRT_USER_START;
#elif defined(HAVE_cpu_context_arm)
	ctx.arm.sp=VIRT_USER_START;
#elif defined(HAVE_cpu_context_x86_64)
	ctx.x86_64.rsp=VIRT_USER_START;
#else
	ctx.riscv.sp=VIRT_USER_START;
#endif
	return check(user_context_is_valid(&ctx),
		"a complete user frame is valid")?0:EIO;
}

REGISTER_DRIVER_SELFTEST(
	review_b1_context,"review-b1-context",
	"invalid user context is rejected",
	invalid_context_test,SELFTEST_DEFAULT
);

#if defined(HAVE_cpu_context_aarch64)
static int break_test(void){
	cpu_context ctx={0};
	bool low_pc_preserved,low_handled,high_handled;
	ctx.arch=ARCH_ARM64;
	ctx.arm64.elr=VIRT_USER_START;
	ctx.arm64.sp=VIRT_USER_START+PAGE_SIZE;
	ctx.arm64.esr=(uint64_t)ESR_EC_BRK_AARCH64<<26;
	low_handled=arm64_handle_break(
		EXC_EL_LOW|EXC_TYPE_SYNC,&ctx
	);
	low_pc_preserved=ctx.arm64.elr==VIRT_USER_START;
	high_handled=arm64_handle_break(
		EXC_EL_CUR|EXC_TYPE_SYNC,&ctx
	);
	return check(low_handled&&low_pc_preserved,
		"EL0 BRK posts SIGTRAP without advancing the saved PC")&&
		check(!high_handled,
		"EL1 BRK remains with the fatal exception path")?0:EIO;
}

static int crash_frame_test(void){
	cpu_context*ctx=calloc(1,sizeof(*ctx));
	bool zero_tail=true;
	if(!ctx)return ENOMEM;
	memset(ctx,0xa5,sizeof(*ctx));
	ctx->arch=ARCH_ARM64;
	ctx->arm64.elr=VIRT_USER_START;
	memzero(&last_crash,sizeof(last_crash));
	arm64_capture_fatal_frame(ctx);
	for(size_t offset=CPU_CONTEXT_FRAME_SIZE;offset<sizeof(last_crash);offset++)
		if(((uint8_t*)&last_crash)[offset])zero_tail=false;
	free(ctx);
	return check(last_crash.arch==ARCH_ARM64&&zero_tail,
		"fatal exception records only the built trap frame")?0:EIO;
}

REGISTER_DRIVER_SELFTEST(
	review_b1_break,"review-b1-trap",
	"BRK delivery and fatal trap-frame bounds",
	break_test,SELFTEST_DEFAULT
);
REGISTER_DRIVER_SELFTEST(
	review_b1_crash,"review-b1-crash-frame",
	"fatal exception copies only the built CPU frame",
	crash_frame_test,SELFTEST_DEFAULT
);
#endif

static int mmio_test(void){
	uint8_t source[8]={1,2,3,4,5,6,7,8},target[8]={0};
	if(!check(mmio_access_size(4,source,MMIO_ALLOW_32)==4,
		"MMIO width uses the 32-bit allow bit")||
		!check(mmio_access_size(3,source,MMIO_ALLOW_64)==0,
		"MMIO width never exceeds the remaining length")||
		!check(mmio_access_size(3,source,MMIO_ALLOW_64|MMIO_ALLOW_16)==2,
		"MMIO falls back to a width that fits")||
		!check(mmio_access_size(4,source+1,MMIO_ALLOW_32)==0,
		"MMIO width respects source alignment"))return EIO;
	if(!check(mmio_reads(source,target,4,MMIO_ALLOW_32)==0&&
		!memcmp(source,target,4),"MMIO read uses the selected width")||
		!check(mmio_writes(target,source,4,MMIO_ALLOW_32)==0&&
		!memcmp(source,target,4),"MMIO write uses the selected width")||
		!check(mmio_reads(source,target,4,0)==-EINVAL,
		"an empty MMIO width mask returns an error"))return EIO;
	return 0;
}

REGISTER_DRIVER_SELFTEST(
	review_b1_mmio,"review-b1-mmio",
	"MMIO width selection and bounds",
	mmio_test,SELFTEST_DEFAULT
);

static work_struct sleeping_work;

static void sleeping_work_fn(work_struct*work){
	(void)work;
	task_msleep(100);
}

static int workqueue_signal_test(void){
	task*current=task_current();
	signal_state*state=NULL,*saved=NULL;
	bool flushed,cancelled;
	if(!current||!sched_is_enabled())return ENOTSUP;
	if(!(state=signal_state_new()))return ENOMEM;
	INIT_WORK(&sleeping_work,sleeping_work_fn);
	state->pending=sigmask(SIGUSR1);
	saved=current->signals;
	current->signals=state;
	flushed=queue_work(system_wq,&sleeping_work)&&flush_work(&sleeping_work);
	cancelled=queue_work(system_wq,&sleeping_work);
	(void)cancel_work_sync(&sleeping_work);
	cancelled=cancelled&&!work_pending(&sleeping_work);
	current->signals=saved;
	signal_state_free(state);
	return check(flushed&&cancelled,
		"workqueue flush and cancel ignore pending signals")?0:EIO;
}

REGISTER_DRIVER_SELFTEST(
	review_b1_workqueue,"review-b1-workqueue",
	"workqueue synchronization with a pending signal",
	workqueue_signal_test,SELFTEST_DEFAULT
);

static unsigned binding_released;

static void binding_release(exec_binding*binding,task*owner){
	(void)binding;
	(void)owner;
	binding_released++;
}

static int exec_test(void){
	static task self,peer;
	static task owner;
	static const exec_binding_ops ops={.release=binding_release};
	exec_binding binding={.ops=&ops};
	exec_image image={.binding=&binding};
	memzero(&self,sizeof(self));
	memzero(&peer,sizeof(peer));
	memzero(&owner,sizeof(owner));
	self.tgid=11;
	peer.tgid=11;
	peer.state=TASK_RUNNING;
	if(!check(task_exec_thread_candidate(&self,&peer),
		"an exec thread candidate is selected initially"))return EIO;
	peer.exit_thread_only=true;
	if(!check(!task_exec_thread_candidate(&self,&peer),
		"a thread already marked for exec exit is not collected again"))return EIO;
	peer.exit_thread_only=false;
	peer.tgid=12;
	if(!check(!task_exec_thread_candidate(&self,&peer),
		"an exec thread candidate belongs to the same process"))return EIO;
	binding_released=0;
	if(!check(exec_task_adopt(&owner,&image)==0&&owner.exec_binding==&binding&&
		!image.binding,"exec binding ownership transfers to the task"))return EIO;
	exec_task_release(&owner);
	return check(!owner.exec_binding&&binding_released==1,
		"exec binding release runs exactly once")?0:EIO;
}

REGISTER_DRIVER_SELFTEST(
	review_b1_exec,"review-b1-exec",
	"exec thread selection and binding ownership",
	exec_test,SELFTEST_DEFAULT
);

static int reap_entry(void*arg){
	(void)arg;
	return 0;
}

// starts a thread of the current process, or one of its own; what task_start() gave
static int thread_start(bool same){
	int error;
	task*thread=task_create_kernel_ex("review-thread",reap_entry,NULL,TASK_PRIORITY_DEFAULT,false);
	if(!thread)return ENOMEM;
	if(same)thread->tgid=task_current()->tgid;
	if((error=task_start(thread)))task_free(thread);
	else error=selftest_task_join(thread,NULL);
	return error;
}

static int ending_entry(void*arg){
	task*self=task_current();
	(void)arg;
	bool started=thread_start(true)==0;
	self->exit_thread_only=true;
	bool exec_refused=thread_start(true)==EINTR,forked=thread_start(false)==0;
	self->exit_thread_only=false;
	self->group_killed=true;
	bool exit_refused=thread_start(true)==EINTR;
	self->group_killed=false;
	return check(started&&forked,"a process and a live thread's sibling start")&&
		check(exec_refused,"a thread execve is ending starts no other")&&
		check(exit_refused,"a thread its process is ending with starts no other")?0:EIO;
}

static int ending_test(void){
	task*worker;
	int code=0,error;
	if(!sched_is_enabled())return ENOTSUP;
	if(!(worker=task_create_kernel_ex(
		"review-ending",ending_entry,NULL,TASK_PRIORITY_DEFAULT,false
	)))return ENOMEM;
	if((error=task_start(worker))!=0){
		task_free(worker);
		return error;
	}
	error=selftest_task_join(worker,&code);
	return error?:code;
}

REGISTER_DRIVER_SELFTEST(
	review_b1_ending,"review-b1-ending",
	"threads being ended add no thread to their process",
	ending_test,SELFTEST_DEFAULT
);

static int reap_test(void){
	task*worker;
	pid_t pid;
	int error;
	if(!sched_is_enabled())return ENOTSUP;
	if(!(worker=task_create_kernel_ex(
		"review-reap",reap_entry,NULL,TASK_PRIORITY_DEFAULT,true
	)))return ENOMEM;
	pid=task_get_pid(worker);
	if((error=task_start(worker))!=0){
		task_free(worker);
		return error;
	}
	selftest_wait_loop_state("deferred reaper releases the detached task","pid=%d present=1",pid){
		if(!task_find(pid))return 0;
		task_msleep(10);
	}
}

REGISTER_DRIVER_SELFTEST(
	review_b1_reap,"review-b1-reap",
	"detached tasks are released by the deferred reaper",
	reap_test,SELFTEST_DEFAULT
);

static int lock_test(void){
	spinlock lock;
	spinlock_init(&lock);
	return check(sizeof(lock)==WORD_SIZE*2&&lock.cpu==UINTN_MAX,
		"spinlocks retain their per-owner CPU field")?0:EIO;
}

REGISTER_DRIVER_SELFTEST(
	review_b1_lock,"review-b1-lock",
	"spinlock ownership metadata remains initialized",
	lock_test,SELFTEST_DEFAULT
);
