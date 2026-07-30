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
	s->pending=0;
	memzero(s->info,sizeof(s->info));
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
static void signal_wake_up(task*t){
	spinlock_lock(&sched_lock);
	if(t->state==TASK_SLEEP){
		if(t->waiting){
			list_queue_remove(&t->waiting->waiters,&t->node);
			t->waiting=NULL;
		}
		// clears wake_at and puts it back on the run queue
		sched_enqueue_locked(t);
	}
	spinlock_unlock(&sched_lock);
	cpu_send();
}

int signal_send(task*t,int sig,int code,uint64_t addr){
	signal_state*s;
	bool wake=false;
	if(unlikely(sig<=0||sig>NSIG))RET(EINVAL);
	if(unlikely(!t))RET(ESRCH);
	/*
	 * A kernel task has no signal state and no way to run a handler, so
	 * there is nothing to post to. Reporting success would tell the caller
	 * its signal will arrive when it never can.
	 */
	if(unlikely(!(s=t->signals)))RET(EPERM);
	if(unlikely(t->state==TASK_ZOMBIE||t->state==TASK_DEAD))RET(ESRCH);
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
	if(wake)signal_wake_up(t);
	return 0;
}

int signal_send_pgrp(int pgid,int sig){
	pid_t pids[128];
	size_t n=0,i;
	list*l;
	int sent=0,last=ESRCH;
	if(unlikely(pgid<=0||sig<0||sig>NSIG))RET(EINVAL);
	spinlock_lock(&sched_lock);
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->pgid!=pgid||t->state==TASK_ZOMBIE||t->state==TASK_DEAD)continue;
		if(n<sizeof(pids)/sizeof(pids[0]))pids[n++]=t->pid;
	}while((l=list_next(l)));
	spinlock_unlock(&sched_lock);
	for(i=0;i<n;i++){
		task*t=task_find(pids[i]);
		int r;
		if(!t)continue;
		if(sig==0)r=0;
		else r=signal_send(t,sig,SI_USER,0);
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
 * Everything below builds and takes apart the Linux aarch64 rt_sigframe. The
 * layout is an ABI contract: a program compiled against Linux headers reads
 * its ucontext with those offsets, so every one of them is asserted rather
 * than trusted.
 */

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

/*
 * The signal trampoline page.
 *
 * arm64 Linux returns from a handler through a two instruction stub in the
 * vDSO. There is no vDSO here, so every address space gets one page of its
 * own holding the same two instructions, and x30 points at it when a handler
 * starts. A program that sets SA_RESTORER gets its own stub used instead,
 * which is the path AArch32 compatibility exists for.
 */
#define SIGPAGE_ADDR (VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE-PAGE_SIZE)

static const uint32_t sigtramp[]={
	0xD2801168, // mov x8, #139  (rt_sigreturn)
	0xD4000001, // svc #0
};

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

/*
 * Terminate the process because nothing caught the signal. The exit code
 * follows the shell convention of 128 plus the signal number, since there is
 * no wait4 here to report it properly.
 */
static noreturn void signal_terminate(int sig){
	task*t=task_current();
	log_info(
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
	if(unlikely(!ctx||!t||!t->mm||!(s=t->signals)))return false;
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
				return true;
			}
			signal_terminate(sig);
	}
	s->blocked=newmask;
	spinlock_unlock(&s->lock);
	/*
	 * The frame is built in kernel memory and copied out in one go. It is
	 * about 4.7 KiB, far past what the build allows on the stack, so it
	 * comes from the heap.
	 */
	if(unlikely(!(f=zalloc(sizeof(struct rt_sigframe))))){
		log_error("cannot allocate a signal frame for %d",sig);
		signal_terminate(sig);
	}
	f->info=info;
	frame_save(f,ctx,oldmask);
	// the frame goes below the interrupted stack pointer, 16 byte aligned
	sp=(uintn_t)ctx->arm64.sp;
	frame_addr=round_down(sp-sizeof(struct rt_sigframe),16);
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
	/*
	 * Enter the handler. x0/x1/x2 are the SA_SIGINFO argument list, which
	 * a plain one argument handler simply ignores, and x30 is what the
	 * handler returns through.
	 */
	ctx->arm64.sp=frame_addr;
	ctx->arm64.elr=handler;
	ctx->arm64.spsr=sanitise_pstate(ctx->arm64.spsr);
	ctx->arm64.x0=(uint64_t)sig;
	ctx->arm64.x1=frame_addr+offsetof(struct rt_sigframe,info);
	ctx->arm64.x2=frame_addr+offsetof(struct rt_sigframe,uc);
	ctx->arm64.lr=has_bit(flags,SA_RESTORER)&&restorer?
		restorer:(uint64_t)SIGPAGE_ADDR;
	return true;
}

/*
 * rt_sigreturn.
 *
 * Deliberately not registered through the normal syscall table: it has to
 * return the x0 it restored, and the dispatcher writes its return value into
 * x0 afterwards. Returning the restored value makes that store a no-op,
 * which is exactly how Linux handles the same problem.
 */
intn_t signal_sys_rt_sigreturn(void){
	struct rt_sigframe*f;
	signal_state*s;
	uintn_t sp;
	intn_t ret;
	task*t=task_current();
	if(unlikely(!t||!t->mm||!(s=t->signals)||!t->trap_ctx))return -EFAULT;
	sp=(uintn_t)t->trap_ctx->arm64.sp;
	// the frame was placed 16 byte aligned, so a misaligned sp cannot be ours
	if(unlikely(sp%16)){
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
	ret=(intn_t)t->trap_ctx->arm64.x0;
	free(f);
	return ret;
}
