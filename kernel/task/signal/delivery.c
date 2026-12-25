#include"signal-private.h"
#include<kernel/task/tombstone.h>
#include"signal-group.h"
#if defined(HAVE_cpu_context_aarch64)
#include"frame-aarch64.h"
#elif defined(HAVE_cpu_context_arm)
#include"frame-arm.h"
#elif defined(HAVE_cpu_context_x86_64)
#include"frame-x86_64.h"
#elif defined(HAVE_cpu_context_riscv)
#include"frame-riscv.h"
#endif
#if defined(HAVE_cpu_context_riscv)
extern const unsigned char signal_sigtramp[24];
#endif
static_assert(offsetof(struct k_stack_t,ss_sp)==0,"signal stack pointer offset");
static_assert(offsetof(struct k_stack_t,ss_flags)==sizeof(uintn_t),"signal stack flags offset");
static_assert(offsetof(struct k_stack_t,ss_size)==2*sizeof(uintn_t),"signal stack size offset");
static_assert(sizeof(struct k_stack_t)==3*sizeof(uintn_t),"signal stack ABI size");

static bool on_altstack(const signal_state*s,uintn_t sp){
	return !(s->alt_flags&(SS_DISABLE|SS_AUTODISARM))&&sp>s->alt_sp&&sp-s->alt_sp<=s->alt_size;
}

static int stack_valid(const struct k_stack_t*stack){
	uint32_t flags=(uint32_t)stack->ss_flags;
	uint32_t mode=flags&~SS_AUTODISARM;
	if(mode!=0&&mode!=SS_ONSTACK&&mode!=SS_DISABLE)return EINVAL;
	if(mode==SS_DISABLE)return 0;
	if(stack->ss_size<SIGNAL_STACK_MIN)return ENOMEM;
	if(stack->ss_sp<VIRT_USER_START||stack->ss_sp>=VIRT_USER_END||
		stack->ss_size>VIRT_USER_END-stack->ss_sp)return EINVAL;
	return 0;
}

static void stack_apply(signal_state*s,const struct k_stack_t*stack){
	if(stack->ss_flags&SS_DISABLE){
		s->alt_sp=s->alt_size=0;
		s->alt_flags=(uint32_t)stack->ss_flags;
	}else{
		s->alt_sp=stack->ss_sp,s->alt_size=stack->ss_size;
		s->alt_flags=stack->ss_flags&SS_AUTODISARM;
	}
}

intn_t signal_sys_sigaltstack(uintn_t input,uintn_t output){
	task*t=task_current();
	struct k_stack_t old={0},next;
	if(!t||!t->mm||!t->signals||!t->trap_ctx)return -EFAULT;
	signal_state*s=t->signals;
	uintn_t sp=signal_context_sp(t->trap_ctx);
	bool active=on_altstack(s,sp);
	old.ss_sp=s->alt_sp,old.ss_size=s->alt_size;
	old.ss_flags=s->alt_flags|(active?SS_ONSTACK:0);
	if(input){
		if(mm_copy_from_user(t->mm,&next,input,sizeof(next)))return -EFAULT;
		if(active)return -EPERM;
		int r=stack_valid(&next);
		if(r)return -r;
	}
	if(output&&mm_copy_to_user(t->mm,output,&old,sizeof(old)))return -EFAULT;
	if(input)stack_apply(s,&next);
	return 0;
}

/*
 * The signal trampoline page.
 *
 * Linux returns from a handler through a small userspace stub. There is no
 * vDSO here, so every address space gets one page of its own holding the two
 * architecture-specific instructions. A program that sets SA_RESTORER gets
 * its own stub used instead.
 */
int signal_setup_mm(mm_struct*mm){
	int r;
	if(unlikely(!mm))RET(EINVAL);
	/*
	 * Mapped writable only long enough to place the code in it. The
	 * region ends up read and execute, so a process cannot rewrite its
	 * own return path into something else.
	 */
	r=mm_map_area(mm,SIGPAGE_ADDR,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0);
	if(unlikely(r!=0))RET(r);
	r=mm_write_user(mm,SIGPAGE_ADDR,signal_sigtramp,sizeof(signal_sigtramp));
	if(unlikely(r!=0))RET(r);
	r=mm_protect_area(mm,SIGPAGE_ADDR,PAGE_SIZE,VM_READ|VM_EXEC);
	if(unlikely(r!=0))RET(r);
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
 * Terminate the process because nothing caught the signal. The exit code
 * follows the shell convention of 128 plus the signal number, since there is
 * no wait4 here to report it properly.
 */
noreturn void signal_terminate(int sig){
	task*t=task_current();
	log_level level=LOG_VERBOSE;
	switch(sig){
		case SIGILL:
		case SIGABRT:
		case SIGBUS:
		case SIGFPE:
		case SIGSEGV:
		case SIGSYS:
			level=LOG_DEBUG;
			break;
	}
	log_printf(
		level,"task %"FMT_64" (%s) killed by signal %d",
		(int64_t)(t?t->pid:0),t&&t->name?t->name:"(unnamed)",sig
	);
	task_exit_signal(sig);
}

bool signal_deliver(cpu_context*ctx){
	int sig;
	uint64_t handler,flags,restorer,action_mask,newmask,oldmask,blocked;
	uintn_t sp,frame_addr;
	struct rt_sigframe*f;
	struct k_siginfo info;
	signal_state*s;
	signal_handlers*h;
	task*t=task_current();
	uintn_t irq_flags;
	if(unlikely(!ctx||!signal_context_supported(ctx)||!t||!t->mm||!(s=t->signals)))return false;
	again:
	irq_flags=spinlock_lock_irqsave(&s->lock);
	sig=signal_next(s);
	blocked=s->blocked;
	if(sig){
		s->pending&=~sigmask(sig);
		oldmask=s->restore_blocked?s->saved_blocked:s->blocked;
		s->saved_blocked=0;
		s->restore_blocked=false;
		info=s->info[sig-1];
		spinlock_unlock_irqrestore(&s->lock,irq_flags);
	}else{
		spinlock_unlock_irqrestore(&s->lock,irq_flags);
		sig=signal_group_take(t->group,~0ULL,blocked,&info);
		if(!sig)return false;
		irq_flags=spinlock_lock_irqsave(&s->lock);
		oldmask=s->restore_blocked?s->saved_blocked:s->blocked;
		s->saved_blocked=0;
		s->restore_blocked=false;
		spinlock_unlock_irqrestore(&s->lock,irq_flags);
	}
	if(unlikely(!(h=signal_state_handlers_get(s))))return false;
	spinlock_lock(&h->lock);
	handler=h->action[sig-1].handler;
	flags=h->action[sig-1].flags;
	restorer=h->action[sig-1].restorer;
	action_mask=h->action[sig-1].mask;
	// a one shot handler reverts before it runs, not after
	if(has_bit(flags,SA_RESETHAND)&&handler!=SIG_DFL&&handler!=SIG_IGN)
		h->action[sig-1].handler=SIG_DFL;
	spinlock_unlock(&h->lock);
	signal_state_handlers_put(h);
	newmask=oldmask|action_mask;
	if(!has_bit(flags,SA_NODEFER))newmask|=sigmask(sig);
	if(handler==SIG_IGN){
		irq_flags=spinlock_lock_irqsave(&s->lock);
		s->blocked=oldmask;
		spinlock_unlock_irqrestore(&s->lock,irq_flags);
		return true;
	}
	if(handler==SIG_DFL){
		irq_flags=spinlock_lock_irqsave(&s->lock);
		s->blocked=oldmask;
		spinlock_unlock_irqrestore(&s->lock,irq_flags);
		if(signal_default_is_ignore(sig))return true;
		// sent to init while it had it blocked: init has no default action
		if(t->tgid==1&&!signal_init_forced(sig,info.si_code))return true;
		if(sig==SIGSTOP||sig==SIGTSTP||sig==SIGTTIN||sig==SIGTTOU){
			task_stop_current(sig);
			/* A signal may have arrived while this task was stopped, another stop for one, any number of times. */
			if(signal_pending(t))goto again;
			return true;
		}
		uintn_t address=0;
		bool self=info.si_code==SI_USER&&
			(info.kill.si_pid==t->tgid||info.kill.si_pid==t->pid);
		if(info.si_code>SI_USER&&info.si_code<SI_KERNEL)
			address=(uintn_t)info.fault.si_addr;
		tombstone_capture(ctx,sig,info.si_code,address,self);
		signal_terminate(sig);
	}
	irq_flags=spinlock_lock_irqsave(&s->lock);
	s->blocked=newmask;
	spinlock_unlock_irqrestore(&s->lock,irq_flags);
	/*
	 * The frame is built in kernel memory and copied out in one go. Keep it
	 * off the kernel stack: the AArch64 frame in particular is several KiB.
	 */
	f=zalloc(sizeof(struct rt_sigframe));
	if(unlikely(!f)){
		log_error("cannot allocate a signal frame for %d",sig);
		signal_terminate(sig);
	}
	f->info=info;
	syscall_restart_handler(t,ctx,flags);
	signal_frame_save(f,ctx,oldmask);
	sp=signal_context_sp(ctx);
	f->uc.uc_stack.ss_sp=s->alt_sp;
	f->uc.uc_stack.ss_size=s->alt_size;
	f->uc.uc_stack.ss_flags=s->alt_flags|(on_altstack(s,sp)?SS_ONSTACK:0);
	bool alternate=on_altstack(s,sp);
	if(has_bit(flags,SA_ONSTACK)&&!(s->alt_flags&SS_DISABLE)){
		if(!alternate)sp=s->alt_sp+s->alt_size;
		alternate=true;
	}
#if defined(HAVE_cpu_context_arm)
	memcpy(f->retcode,signal_sigtramp,sizeof(signal_sigtramp));
#endif
	// the frame goes below the interrupted stack pointer, ABI aligned
	if(sp<sizeof(struct rt_sigframe)+256){free(f);signal_terminate(SIGSEGV);}
	frame_addr=round_down(sp-sizeof(struct rt_sigframe),SIGNAL_FRAME_ALIGNMENT);
#if defined(HAVE_cpu_context_x86_64)
	if(sp<VIRT_USER_START+128+sizeof(struct rt_sigframe)+16||sp>=VIRT_USER_END){
		free(f);
		signal_terminate(SIGSEGV);
	}
	frame_addr=round_down(sp-128-sizeof(struct rt_sigframe),16)-8;
	f->pretcode=has_bit(flags,SA_RESTORER)&&restorer?restorer:SIGPAGE_ADDR;
	f->uc.uc_mcontext.fpstate=frame_addr+offsetof(struct rt_sigframe,fpstate);
#endif
	if(alternate&&(frame_addr<s->alt_sp||frame_addr>s->alt_sp+s->alt_size-sizeof(*f))){
		free(f);
		signal_terminate(SIGSEGV);
	}
	if(unlikely(mm_copy_to_user(t->mm,frame_addr,f,sizeof(struct rt_sigframe))!=0)){
		free(f);
		/*
		 * The stack is unusable, so there is nowhere to run a handler.
		 * This is what SIGSEGV on an overflowed stack looks like.
		 */
		log_warn("cannot place a signal frame at 0x%"FMT_HN,frame_addr);
		signal_terminate(SIGSEGV);
	}
	free(f);
	if(alternate&&(s->alt_flags&SS_AUTODISARM)){
		s->alt_flags=SS_DISABLE;
		s->alt_sp=s->alt_size=0;
	}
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
#if defined(HAVE_cpu_context_x86_64)
	if(sp<8)signal_terminate(SIGSEGV);
	sp-=8;
#endif
	// a stack pointer that violates the ABI alignment cannot name our frame
	if(unlikely(sp%SIGNAL_FRAME_ALIGNMENT)){
		log_warn("misaligned signal frame at 0x%"FMT_HN,sp);
		signal_terminate(SIGSEGV);
	}
	f=zalloc(sizeof(struct rt_sigframe));
	if(unlikely(!f))return -ENOMEM;
	if(unlikely(mm_copy_from_user(t->mm,f,sp,sizeof(struct rt_sigframe))!=0)){
		free(f);
		log_warn("cannot read the signal frame at 0x%"FMT_HN,sp);
		signal_terminate(SIGSEGV);
	}
#if defined(HAVE_cpu_context_x86_64)||defined(HAVE_cpu_context_riscv)
	if(!signal_frame_valid(f,sp)){
		free(f);
		signal_terminate(SIGSEGV);
	}
#if defined(HAVE_cpu_context_x86_64)
	f->uc.uc_mcontext.fpstate=sp+offsetof(struct rt_sigframe,fpstate);
#endif
#endif
	if(stack_valid(&f->uc.uc_stack)){free(f);signal_terminate(SIGSEGV);}
	signal_frame_restore(f,t->trap_ctx);
	stack_apply(s,&f->uc.uc_stack);
	uintn_t irq_flags=spinlock_lock_irqsave(&s->lock);
	// SIGKILL and SIGSTOP cannot be blocked, whatever the frame says
	s->blocked=f->uc.uc_sigmask&~(sigmask(SIGKILL)|sigmask(SIGSTOP));
	spinlock_unlock_irqrestore(&s->lock,irq_flags);
	ret=signal_context_return_value(t->trap_ctx);
	free(f);
	return ret;
}
