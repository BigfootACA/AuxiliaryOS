/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Signal state, posting and default actions
 *
 * Delivery into a user handler lives in the same file, further down; this
 * half is what a signal is before anyone catches it.
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
// esr.h before context.h: it is what gives cpu_context its decoded esr view
#include<reference/esr.h>
#include<context.h>
#include"task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "signal: "
#include<stdio.h>
#include<platform.h>
#include<kernel/signal.h>

signal_state*signal_state_new(void){
	signal_state*s;
	if(unlikely(!(s=zalloc(sizeof(signal_state)))))EPRET(ENOMEM);
	s->lock=(spinlock)spinlock_initiator;
	// every action starts at SIG_DFL, which zalloc already gave us
	return s;
}

/*
 * fork inherits the handlers and the blocked mask but not the pending set:
 * a signal sent to the parent was sent to the parent.
 */
signal_state*signal_state_clone(signal_state*src){
	signal_state*s;
	if(unlikely(!src))return signal_state_new();
	if(unlikely(!(s=signal_state_new())))return NULL;
	spinlock_lock(&src->lock);
	memcpy(s->action,src->action,sizeof(s->action));
	s->blocked=src->blocked;
	spinlock_unlock(&src->lock);
	return s;
}

void signal_state_free(signal_state*s){
	if(unlikely(!s))return;
	free(s);
}

void signal_state_exec(signal_state*s){
	int i;
	if(unlikely(!s))return;
	spinlock_lock(&s->lock);
	/*
	 * exec replaces caught dispositions with SIG_DFL, but it does not
	 * discard pending signals (or the siginfo which belongs to them).  In
	 * particular, a SIGKILL posted while this task is entering the new image
	 * must still be delivered after exec completes.
	 */
	for(i=0;i<NSIG;i++){
		if(s->action[i].handler==SIG_IGN)continue;
		memzero(&s->action[i],sizeof(s->action[i]));
	}
	spinlock_unlock(&s->lock);
}

/*
 * What happens to a signal nobody installed a handler for. Only two outcomes
 * are implemented: ignore it, or terminate the process. Stop and continue
 * would need job control, which needs a session and a controlling terminal,
 * and neither exists.
 */
bool signal_default_is_ignore(int sig){
	switch(sig){
		case SIGCHLD:
		case SIGURG:
		case SIGWINCH:
		case SIGCONT:
			return true;
		default:
			return false;
	}
}

bool signal_default_is_fatal(int sig){
	if(sig<=0||sig>NSIG)return false;
	return !signal_default_is_ignore(sig);
}

bool signal_pending(task*t){
	bool ret;
	signal_state*s;
	if(unlikely(!t||!(s=t->signals)))return false;
	spinlock_lock(&s->lock);
	ret=(s->pending&~s->blocked)!=0;
	spinlock_unlock(&s->lock);
	return ret;
}

/*
 * Wake a task that is sleeping interruptibly so it can notice the signal.
 * task_wake() cannot be used: it treats TASK_SLEEP and TASK_UNINTERRUPT
 * identically, and an uninterruptible sleep is exactly the one that must be
 * left alone.
 */
static void signal_wake_up(task*t,bool stopped){
	bool woken=false;
	sched_lock_acquire();
	if(t->state==TASK_SLEEP||(stopped&&t->state==TASK_STOPPED)){
		if(t->waiting){
			list_queue_remove(&t->waiting->waiters,&t->node);
			t->waiting=NULL;
			t->queue_kind=TASK_QUEUE_NONE;
		}
		// clears wake_at and puts it back on the run queue
		sched_enqueue_locked(t);
		woken=true;
	}
	sched_lock_release();
	if(woken)sched_notify();
}

int signal_send(task*t,int sig,int code,uint64_t addr){
	signal_state*s;
	bool wake=false;
	if(unlikely(sig<=0||sig>NSIG))RET(EINVAL);
	if(unlikely(!t))RET(ESRCH);
	sched_lock_acquire();
	if(unlikely(t->state==TASK_ZOMBIE||t->state==TASK_DEAD)){
		sched_lock_release();
		RET(ESRCH);
	}
	s=t->signals;
	sched_lock_release();
	/*
	 * A kernel task has no signal state and no way to run a handler, so
	 * there is nothing to post to. Reporting success would tell the caller
	 * its signal will arrive when it never can.
	 */
	if(unlikely(!s))RET(EPERM);
	if(sig==SIGCONT)task_continue(t);
	spinlock_lock(&s->lock);
	/*
	 * SIGKILL and SIGSTOP can be neither blocked nor caught, so force
	 * their action back to the default on the way in rather than checking
	 * for them at every point that consults the table.
	 */
	if(sig==SIGKILL||sig==SIGSTOP){
		s->blocked&=~sigmask(sig);
		s->action[sig-1].handler=SIG_DFL;
	}
	/*
	 * Ignored signals are discarded rather than left pending. In
	 * particular, the default-ignored SIGCHLD must not interrupt a blocking
	 * syscall merely because a waitable child changed state.
	 */
	if(s->action[sig-1].handler==SIG_IGN||
	   (s->action[sig-1].handler==SIG_DFL&&signal_default_is_ignore(sig))){
		s->pending&=~sigmask(sig);
		spinlock_unlock(&s->lock);
		return 0;
	}
	/*
	 * Standard signals are not queued. If one is already pending its
	 * siginfo is replaced, which is what POSIX specifies outside the
	 * realtime range.
	 */
	s->pending|=sigmask(sig);
	memzero(&s->info[sig-1],sizeof(s->info[sig-1]));
	s->info[sig-1].si_signo=sig;
	s->info[sig-1].si_code=code;
	if(code==SI_USER){
		task*cur=task_current();
		s->info[sig-1].kill.si_pid=cur?(int32_t)cur->pid:0;
	}else s->info[sig-1].fault.si_addr=addr;
	// only an unblocked signal is worth interrupting a sleep for
	wake=(s->pending&~s->blocked)!=0;
	spinlock_unlock(&s->lock);
	/* SIGKILL must also release a task stopped by SIGSTOP. */
	if(wake)signal_wake_up(t,sig==SIGKILL);
	return 0;
}

int signal_send_pgrp(int pgid,int sig){
	pid_t pids[128];
	size_t n=0,i;
	list*l;
	int sent=0,last=ESRCH;
	if(unlikely(pgid<=0||sig<0||sig>NSIG))RET(EINVAL);
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->pgid!=pgid||t->state==TASK_ZOMBIE||t->state==TASK_DEAD)continue;
		if(n<sizeof(pids)/sizeof(pids[0]))pids[n++]=t->pid;
	}while((l=list_next(l)));
	sched_lock_release();
	for(i=0;i<n;i++){
		task*t=task_find_get(pids[i]);
		int r;
		if(!t)continue;
		if(sig==0)r=0;
		else r=signal_send(t,sig,SI_USER,0);
		task_put(t);
		if(r==0)sent++;
		else last=r;
	}
	return sent?0:last;
}

int signal_raise(int sig,int code,uint64_t addr){
	return signal_send(task_current(),sig,code,addr);
}

/*
 * ---------------------------------------------------------------- the frame
 *
 * Everything below builds and takes apart the Linux rt_sigframe for the
 * architecture being compiled. The layout is an ABI contract: a program
 * compiled against Linux headers reads its ucontext with those offsets, so
 * every one of them is asserted rather than trusted.
 */

#if defined(HAVE_cpu_context_aarch64)
struct sigcontext{
	uint64_t fault_address;
	uint64_t regs[31];
	uint64_t sp;
	uint64_t pc;
	uint64_t pstate;
	// context records live in here, terminated by a null header
	uint8_t __reserved[4096] cdecl_attr(aligned(16));
};

struct k_stack_t{
	uint64_t ss_sp;
	int32_t ss_flags;
	uint32_t _pad;
	uint64_t ss_size;
};

struct k_ucontext{
	uint64_t uc_flags;
	uint64_t uc_link;
	struct k_stack_t uc_stack;
	uint64_t uc_sigmask;
	uint8_t __unused[1024/8-sizeof(uint64_t)];
	struct sigcontext uc_mcontext;
};

struct rt_sigframe{
	struct k_siginfo info;
	struct k_ucontext uc;
};

struct aarch64_ctx{
	uint32_t magic;
	uint32_t size;
};

#define FPSIMD_MAGIC 0x46508001

struct fpsimd_context{
	struct aarch64_ctx head;
	uint32_t fpsr;
	uint32_t fpcr;
	// two 64 bit halves rather than __uint128_t, which needs no alignment help
	uint64_t vregs[64];
};

static_assert(sizeof(struct k_siginfo)==128,"siginfo size mismatch");
static_assert(sizeof(struct k_stack_t)==24,"stack_t size mismatch");
static_assert(offsetof(struct k_ucontext,uc_sigmask)==0x28,"uc_sigmask offset mismatch");
/*
 * 0xB0 and not 0xA8: __unused ends at 0xA8, but sigcontext is 16 byte
 * aligned through its __reserved member, so eight bytes of padding appear in
 * front of it. This is the offset a hand written layout gets wrong.
 */
static_assert(offsetof(struct k_ucontext,uc_mcontext)==0xB0,"uc_mcontext offset mismatch");
static_assert(sizeof(struct fpsimd_context)==528,"fpsimd_context size mismatch");

#define SIGNAL_FRAME_ALIGNMENT 16

static const uint32_t sigtramp[]={
	0xD2801168, // mov x8, #139  (rt_sigreturn)
	0xD4000001, // svc #0
};

#elif defined(HAVE_cpu_context_arm)

struct sigcontext{
	uint32_t trap_no;
	uint32_t error_code;
	uint32_t oldmask;
	union{
		struct{
			uint32_t arm_r0,arm_r1,arm_r2,arm_r3,arm_r4;
			uint32_t arm_r5,arm_r6,arm_r7,arm_r8,arm_r9;
			uint32_t arm_r10,arm_fp,arm_ip;
		};
		uint32_t regs[13];
	};
	uint32_t arm_sp;
	uint32_t arm_lr;
	uint32_t arm_pc;
	uint32_t arm_cpsr;
	uint32_t fault_address;
};

struct k_stack_t{
	uint32_t ss_sp;
	int32_t ss_flags;
	uint32_t ss_size;
};

struct k_ucontext{
	uint32_t uc_flags;
	uint32_t uc_link;
	struct k_stack_t uc_stack;
	struct sigcontext uc_mcontext;
	uint64_t uc_sigmask;
	uint32_t uc_regspace[128] cdecl_attr(aligned(8));
};

struct rt_sigframe{
	struct k_siginfo info;
	struct k_ucontext uc;
	uint32_t retcode[2];
};

static_assert(sizeof(struct k_siginfo)==128,"siginfo size mismatch");
static_assert(offsetof(struct k_siginfo,fault.si_addr)==0x0C,"siginfo address offset mismatch");
static_assert(sizeof(struct sigcontext)==84,"sigcontext size mismatch");
static_assert(offsetof(struct sigcontext,arm_r0)==0x0C,"sigcontext r0 offset mismatch");
static_assert(offsetof(struct sigcontext,arm_sp)==0x40,"sigcontext sp offset mismatch");
static_assert(offsetof(struct sigcontext,arm_cpsr)==0x4C,"sigcontext cpsr offset mismatch");
static_assert(sizeof(struct k_stack_t)==12,"stack_t size mismatch");
static_assert(offsetof(struct k_ucontext,uc_mcontext)==0x14,"uc_mcontext offset mismatch");
static_assert(offsetof(struct k_ucontext,uc_sigmask)==0x68,"uc_sigmask offset mismatch");
static_assert(offsetof(struct k_ucontext,uc_regspace)==0x70,"uc_regspace offset mismatch");
static_assert(sizeof(struct k_ucontext)==0x270,"ucontext size mismatch");
static_assert(offsetof(struct rt_sigframe,uc)==0x80,"rt_sigframe ucontext offset mismatch");
static_assert(offsetof(struct rt_sigframe,retcode)==0x2F0,"rt_sigframe retcode offset mismatch");
static_assert(sizeof(struct rt_sigframe)==0x2F8,"rt_sigframe size mismatch");

#define SIGNAL_FRAME_ALIGNMENT 8

static const uint32_t sigtramp[]={
	0xE3A0708B, // mov r7, #139  (rt_sigreturn)
	0xEF000000, // svc #0
};

#endif

/*
 * The signal trampoline page.
 *
 * Linux returns from a handler through a small userspace stub. There is no
 * vDSO here, so every address space gets one page of its own holding the two
 * architecture-specific instructions. A program that sets SA_RESTORER gets
 * its own stub used instead.
 */
#define SIGPAGE_ADDR (VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE-PAGE_SIZE)

int signal_setup_mm(mm_struct*mm){
	int r;
	if(unlikely(!mm))RET(EINVAL);
	/*
	 * Mapped writable only long enough to place the code in it. The
	 * region ends up read and execute, so a process cannot rewrite its
	 * own return path into something else.
	 */
	if(unlikely((r=mm_map_area(
		mm,SIGPAGE_ADDR,PAGE_SIZE,
		VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	))!=0))RET(r);
	if(unlikely((r=mm_write_user(
		mm,SIGPAGE_ADDR,sigtramp,sizeof(sigtramp)
	))!=0))RET(r);
	if(unlikely((r=mm_protect_area(
		mm,SIGPAGE_ADDR,PAGE_SIZE,VM_READ|VM_EXEC
	))!=0))RET(r);
	return 0;
}

// the lowest numbered deliverable signal, 0 when there is none
static int signal_next(signal_state*s){
	int i;
	uint64_t ready=s->pending&~s->blocked;
	if(!ready)return 0;
	for(i=1;i<=NSIG;i++)if(ready&sigmask(i))return i;
	return 0;
}

#if defined(HAVE_cpu_context_aarch64)
/*
 * A pstate coming back from user memory cannot be trusted. Linux checks that
 * the mode is EL0t and that DAIF is clear and refuses the frame otherwise;
 * forcing those bits here is the same guarantee, and means a corrupted frame
 * kills the process rather than returning it into EL1 with interrupts off.
 */
#define PSR_MODE_MASK 0x0000000FULL
#define PSR_DAIF_MASK 0x000003C0ULL

static uint64_t sanitise_pstate(uint64_t pstate){
	// EL0t, interrupts enabled, everything else the user's business
	pstate&=~(PSR_MODE_MASK|PSR_DAIF_MASK);
	return pstate;
}

static void frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask){
	int i;
	struct fpsimd_context*fp;
	struct aarch64_ctx*end;
	cpu_context_aarch64*cpu=&ctx->arm64;
	f->uc.uc_sigmask=mask;
	for(i=0;i<31;i++)f->uc.uc_mcontext.regs[i]=cpu->gregs[i];
	f->uc.uc_mcontext.sp=cpu->sp;
	f->uc.uc_mcontext.pc=cpu->elr;
	f->uc.uc_mcontext.pstate=cpu->spsr;
	f->uc.uc_mcontext.fault_address=cpu->far;
	/*
	 * The vector registers have to travel with the frame. A handler is
	 * ordinary compiled code and will use them, and without this the
	 * interrupted computation would come back with them clobbered.
	 */
	fp=(struct fpsimd_context*)f->uc.uc_mcontext.__reserved;
	fp->head.magic=FPSIMD_MAGIC;
	fp->head.size=sizeof(*fp);
	fp->fpsr=(uint32_t)cpu->fpsr;
	fp->fpcr=0;
	memcpy(fp->vregs,cpu->vregs,sizeof(fp->vregs));
	// a zero header ends the record list
	end=(struct aarch64_ctx*)(f->uc.uc_mcontext.__reserved+sizeof(*fp));
	end->magic=0,end->size=0;
}

static void frame_restore(struct rt_sigframe*f,cpu_context*ctx){
	int i;
	const struct fpsimd_context*fp;
	cpu_context_aarch64*cpu=&ctx->arm64;
	for(i=0;i<31;i++)cpu->gregs[i]=f->uc.uc_mcontext.regs[i];
	cpu->sp=f->uc.uc_mcontext.sp;
	cpu->elr=f->uc.uc_mcontext.pc;
	cpu->spsr=sanitise_pstate(f->uc.uc_mcontext.pstate);
	fp=(const struct fpsimd_context*)f->uc.uc_mcontext.__reserved;
	if(fp->head.magic==FPSIMD_MAGIC&&fp->head.size==sizeof(*fp)){
		cpu->fpsr=fp->fpsr;
		memcpy(cpu->vregs,fp->vregs,sizeof(fp->vregs));
	}
}

static bool signal_context_supported(cpu_context*ctx){
	return ctx->arch==ARCH_ARM64;
}

static uintn_t signal_context_sp(cpu_context*ctx){
	return (uintn_t)ctx->arm64.sp;
}

static void signal_context_enter(
	cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret
){
	ctx->arm64.sp=frame_addr;
	ctx->arm64.elr=handler;
	ctx->arm64.spsr=sanitise_pstate(ctx->arm64.spsr);
	ctx->arm64.x0=(uint64_t)sig;
	ctx->arm64.x1=frame_addr+offsetof(struct rt_sigframe,info);
	ctx->arm64.x2=frame_addr+offsetof(struct rt_sigframe,uc);
	ctx->arm64.lr=ret;
}

static intn_t signal_context_return_value(cpu_context*ctx){
	return (intn_t)ctx->arm64.x0;
}

#elif defined(HAVE_cpu_context_arm)

#define ARM_CPSR_E BIT(9)
#define ARM_CPSR_J BIT(24)

static uint32_t sanitise_cpsr(uint32_t cpsr){
	/* User mode with asynchronous exceptions enabled; Jazelle/endian state off. */
	cpsr&=~(ARM_CPSR_MODE_MASK|ARM_CPSR_AIF_MASK|ARM_CPSR_E|ARM_CPSR_J);
	return cpsr|ARM_CPSR_MODE_USR;
}

static void frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask){
	int i;
	struct sigcontext*m=&f->uc.uc_mcontext;
	cpu_context_arm*cpu=&ctx->arm;
	f->uc.uc_sigmask=mask;
	m->trap_no=cpu->vector;
	m->error_code=cpu->fsr;
	m->oldmask=(uint32_t)mask;
	for(i=0;i<13;i++)m->regs[i]=cpu->gregs[i];
	m->arm_sp=cpu->sp;
	m->arm_lr=cpu->lr;
	m->arm_pc=cpu->pc;
	m->arm_cpsr=cpu->cpsr;
	m->fault_address=cpu->far;
}

static void frame_restore(struct rt_sigframe*f,cpu_context*ctx){
	int i;
	struct sigcontext*m=&f->uc.uc_mcontext;
	cpu_context_arm*cpu=&ctx->arm;
	for(i=0;i<13;i++)cpu->gregs[i]=m->regs[i];
	cpu->sp=m->arm_sp;
	cpu->lr=m->arm_lr;
	cpu->pc=m->arm_pc;
	cpu->cpsr=sanitise_cpsr(m->arm_cpsr);
}

static bool signal_context_supported(cpu_context*ctx){
	return ctx->arch==ARCH_ARM;
}

static uintn_t signal_context_sp(cpu_context*ctx){
	return (uintn_t)ctx->arm.sp;
}

static void signal_context_enter(
	cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret
){
	uint32_t target=(uint32_t)handler;
	ctx->arm.sp=(uint32_t)frame_addr;
	ctx->arm.pc=target&~1U;
	ctx->arm.cpsr=sanitise_cpsr(ctx->arm.cpsr);
	if(target&1U)ctx->arm.cpsr|=ARM_CPSR_T;
	else ctx->arm.cpsr&=~ARM_CPSR_T;
	ctx->arm.r0=(uint32_t)sig;
	ctx->arm.r1=(uint32_t)(frame_addr+offsetof(struct rt_sigframe,info));
	ctx->arm.r2=(uint32_t)(frame_addr+offsetof(struct rt_sigframe,uc));
	ctx->arm.lr=(uint32_t)ret;
}

static intn_t signal_context_return_value(cpu_context*ctx){
	return (intn_t)(uintn_t)ctx->arm.r0;
}

#endif

/*
 * Terminate the process because nothing caught the signal. The exit code
 * follows the shell convention of 128 plus the signal number, since there is
 * no wait4 here to report it properly.
 */
static noreturn void signal_terminate(int sig){
	task*t=task_current();
	log_level level=LOG_VERBOSE;
	switch(sig) {
		case SIGILL:
		case SIGABRT:
		case SIGBUS:
		case SIGFPE:
		case SIGSEGV:
		case SIGSYS:
			level=LOG_DEBUG;
			break;
	}
	log_printf(level,
		"task %"FMT_64" (%s) killed by signal %d",
		t?t->pid:0,t&&t->name?t->name:"(unnamed)",sig
	);
	task_exit_signal(sig);
}

bool signal_deliver(cpu_context*ctx){
	int sig;
	uint64_t handler,flags,restorer,newmask,oldmask;
	uintn_t sp,frame_addr;
	struct rt_sigframe*f;
	struct k_siginfo info;
	signal_state*s;
	task*t=task_current();
	if(unlikely(
		!ctx||!signal_context_supported(ctx)||!t||!t->mm||!(s=t->signals)
	))return false;
	spinlock_lock(&s->lock);
	if(!(sig=signal_next(s))){
		spinlock_unlock(&s->lock);
		return false;
	}
	s->pending&=~sigmask(sig);
	handler=s->action[sig-1].handler;
	flags=s->action[sig-1].flags;
	restorer=s->action[sig-1].restorer;
	oldmask=s->blocked;
	newmask=oldmask|s->action[sig-1].mask;
	if(!has_bit(flags,SA_NODEFER))newmask|=sigmask(sig);
	info=s->info[sig-1];
	// a one shot handler reverts before it runs, not after
	if(has_bit(flags,SA_RESETHAND)&&handler!=SIG_DFL&&handler!=SIG_IGN)
		s->action[sig-1].handler=SIG_DFL;
	if(handler==SIG_IGN){
		spinlock_unlock(&s->lock);
		return true;
	}
		if(handler==SIG_DFL){
			spinlock_unlock(&s->lock);
			if(signal_default_is_ignore(sig))return true;
			if(sig==SIGSTOP||sig==SIGTSTP||sig==SIGTTIN||sig==SIGTTOU){
				task_stop_current(sig);
				/* A signal may have arrived while this task was stopped. */
				if(signal_pending(task_current()))signal_deliver(ctx);
				return true;
			}
			signal_terminate(sig);
	}
	s->blocked=newmask;
	spinlock_unlock(&s->lock);
	/*
	 * The frame is built in kernel memory and copied out in one go. Keep it
	 * off the kernel stack: the AArch64 frame in particular is several KiB.
	 */
	if(unlikely(!(f=zalloc(sizeof(struct rt_sigframe))))){
		log_error("cannot allocate a signal frame for %d",sig);
		signal_terminate(sig);
	}
	f->info=info;
	frame_save(f,ctx,oldmask);
	#if defined(HAVE_cpu_context_arm)
	memcpy(f->retcode,sigtramp,sizeof(sigtramp));
	#endif
	// the frame goes below the interrupted stack pointer, ABI aligned
	sp=signal_context_sp(ctx);
	frame_addr=round_down(sp-sizeof(struct rt_sigframe),SIGNAL_FRAME_ALIGNMENT);
	if(unlikely(mm_copy_to_user(
		t->mm,frame_addr,f,sizeof(struct rt_sigframe)
	)!=0)){
		free(f);
		/*
		 * The stack is unusable, so there is nowhere to run a handler.
		 * This is what SIGSEGV on an overflowed stack looks like.
		 */
		log_warn("cannot place a signal frame at 0x%"FMT_HN,frame_addr);
		signal_terminate(SIGSEGV);
	}
	free(f);
	/* Install the ABI argument registers and the handler return address. */
	signal_context_enter(
		ctx,frame_addr,sig,handler,
		(uintn_t)(has_bit(flags,SA_RESTORER)&&restorer?restorer:SIGPAGE_ADDR)
	);
	return true;
}

/*
 * rt_sigreturn.
 *
 * Deliberately not registered through the normal syscall table: it has to
 * return the syscall-result register it restored, and the dispatcher writes
 * its return value back into that same register afterwards. Returning the
 * restored value makes that store a no-op, just as Linux does.
 */
intn_t signal_sys_rt_sigreturn(void){
	struct rt_sigframe*f;
	signal_state*s;
	uintn_t sp;
	intn_t ret;
	task*t=task_current();
	if(unlikely(!t||!t->mm||!(s=t->signals)||!t->trap_ctx))return -EFAULT;
	if(unlikely(!signal_context_supported(t->trap_ctx)))return -EFAULT;
	sp=signal_context_sp(t->trap_ctx);
	// a stack pointer that violates the ABI alignment cannot name our frame
	if(unlikely(sp%SIGNAL_FRAME_ALIGNMENT)){
		log_warn("misaligned signal frame at 0x%"FMT_HN,sp);
		signal_terminate(SIGSEGV);
	}
	if(unlikely(!(f=zalloc(sizeof(struct rt_sigframe)))))return -ENOMEM;
	if(unlikely(mm_copy_from_user(
		t->mm,f,sp,sizeof(struct rt_sigframe)
	)!=0)){
		free(f);
		log_warn("cannot read the signal frame at 0x%"FMT_HN,sp);
		signal_terminate(SIGSEGV);
	}
	frame_restore(f,t->trap_ctx);
	spinlock_lock(&s->lock);
	// SIGKILL and SIGSTOP cannot be blocked, whatever the frame says
	s->blocked=f->uc.uc_sigmask&~(sigmask(SIGKILL)|sigmask(SIGSTOP));
	spinlock_unlock(&s->lock);
	ret=signal_context_return_value(t->trap_ctx);
	free(f);
	return ret;
}
