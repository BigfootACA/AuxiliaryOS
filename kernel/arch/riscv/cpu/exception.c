#include<asm.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<stdbool.h>
#include<stdarg.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/vma.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq.h>
#include<kernel/task/context.h>
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task-api.h>
#include<kernel/task/signal.h>
#include<irqflags.h>
#include<exception.h>
#include<platform.h>
#include<tlb.h>

static void fatal_trap(cpu_context*ctx,uintn_t cause,uintn_t value){
	/* Printing goes through code compiled for the F/D ABI. */
	asm volatile("csrs sstatus,%0"::"r"((uintn_t)(3<<13)));
	log_emerg(
		"Unhandled CPU Exception cause=0x%"FMT_H64" pc=0x%"FMT_H64
		" value=0x%"FMT_H64" sstatus=0x%"FMT_H64,
		(uint64_t)cause,(uint64_t)ctx->riscv.pc,(uint64_t)value,
		(uint64_t)ctx->riscv.sstatus
	);
	panic_advance(0,false,"Unhandled CPU Exception");
}

void arch_trap_handler(cpu_context*ctx,uintn_t cause){
	extern bool mm_handle_fault(cpu_context*ctx);
	extern void irq_handle(cpu_context*ctx);
	extern bool clockevent_handle_irq(void);
	if(!(ctx->riscv.sstatus&(3<<13))){
		asm volatile("csrs sstatus,%0"::"r"((uintn_t)(3<<13)));
		log_emerg("trap with fp off cause=0x%"FMT_H64" pc=0x%"FMT_H64
			" sstatus=0x%"FMT_H64,(uint64_t)cause,(uint64_t)ctx->riscv.pc,
			(uint64_t)ctx->riscv.sstatus);
	}
	bool user=!!(ctx->riscv.sstatus&RISCV_SSTATUS_SPP)==false;
	task*t=task_current();
	syscall_result result=SYSCALL_NOT_HANDLED;
	bool user_sync=user&&!(cause&RISCV_SCAUSE_INTR);
	if(user&&t)t->user_frame=ctx;
	/* Synchronous traps enter with SIE clear.  They are task context, so
	 * enable local interrupts before running a syscall or resolving a fault.
	 * External interrupts remain masked while their handler runs. */
	if(user_sync){
		arch_local_irq_enable();
	}
	if(!(cause&RISCV_SCAUSE_INTR)){
		#if defined(CONFIG_MM_SELFTEST)&&__riscv_xlen==64
		extern bool riscv_tlb_test_fault(cpu_context*context);
		if(riscv_tlb_test_fault(ctx)){
			return;
		}
		#endif
		if((result=syscall_handle(ctx))!=SYSCALL_NOT_HANDLED){
			if(ctx->riscv.pc==ctx->riscv.sepc)ctx->riscv.pc+=4;
		}else if(!mm_handle_fault(ctx)&&!(user&&t&&exec_task_fault(t,ctx))){
			if(!user)fatal_trap(ctx,cause,ctx->riscv.stval);
			int sig=cause==2?SIGILL:cause==3?SIGTRAP:SIGSEGV;
			signal_raise(sig,1,ctx->riscv.stval);
		}
	}else if((cause&RISCV_SCAUSE_MASK)==5)
		clockevent_handle_irq();
	else if((cause&RISCV_SCAUSE_MASK)==1)
		riscv_tlb_ipi();
	else if((cause&RISCV_SCAUSE_INTR)!=0)
		irq_handle(ctx);
	if(!user)return;
	/* Keep the final scheduler and signal checks masked around the sret frame. */
	bool resume_pending=result!=SYSCALL_REJECTED;
	bool resume_retry_pending=false;
	bool checkpoint_pending=result==SYSCALL_REJECTED;
	arch_local_irq_disable();
	for(;;){
		t=task_current();
		if(t&&t->need_resched){
			task*before=t;
			uint64_t switches=before?before->switches:0;
			arch_local_irq_enable();
			t=task_current();
			if(t&&t->need_resched){
				t->need_resched=false;
				schedule();
			}
			arch_local_irq_disable();
			t=task_current();
			/* Do not replay a callback staged before a no-op schedule. */
			if(t!=before||(t&&t->switches!=switches)){
				resume_pending=result!=SYSCALL_REJECTED;
				checkpoint_pending=result==SYSCALL_REJECTED;
			}
			continue;
		}
		if(resume_pending){
			task*before=t;
			uint64_t switches=before?before->switches:0;
			arch_local_irq_enable();
			if(resume_retry_pending)exec_task_resume_retry(task_current(),ctx);
			else exec_task_resume(task_current(),ctx);
			arch_local_irq_disable();
			resume_pending=false;
			resume_retry_pending=true;
			t=task_current();
			if(t!=before||(t&&t->switches!=switches)){
				resume_pending=result!=SYSCALL_REJECTED;
				checkpoint_pending=result==SYSCALL_REJECTED;
				continue;
			}
		}else if(checkpoint_pending){
			task*before=t;
			uint64_t switches=before?before->switches:0;
			arch_local_irq_enable();
			sched_handoff_checkpoint();
			arch_local_irq_disable();
			checkpoint_pending=false;
			t=task_current();
			if(t!=before||(t&&t->switches!=switches)){
				resume_pending=result!=SYSCALL_REJECTED;
				checkpoint_pending=result==SYSCALL_REJECTED;
				resume_retry_pending=false;
				continue;
			}
		}
		t=task_current();
		if(t&&t->need_resched){
			continue;
		}
		if(t&&signal_pending(t)){
			task*before=t;
			uint64_t switches=before->switches;
			bool delivered;
			arch_local_irq_enable();
			delivered=signal_deliver(ctx);
			arch_local_irq_disable();
			t=task_current();
			if(t!=before||(t&&t->switches!=switches)){
				resume_pending=result!=SYSCALL_REJECTED;
				checkpoint_pending=result==SYSCALL_REJECTED;
				continue;
			}
			if(!delivered&&signal_pending(t))break;
			continue;
		}
		break;
	}
	signal_restore_deferred_mask(task_current());
	syscall_restart_finish(task_current(),ctx);
	if(ctx->riscv.pc<VIRT_USER_START||ctx->riscv.pc>=VIRT_USER_END||
		ctx->riscv.sp<VIRT_USER_START||ctx->riscv.sp>=VIRT_USER_END)task_exit_signal(SIGSEGV);
}
