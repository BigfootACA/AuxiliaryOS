#include<asm.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<stdbool.h>
#include<stdarg.h>
#include<kernel/mm/fault.h>
#include<kernel/core/kernel.h>
#include<kernel/task/syscall.h>
#include<kernel/core/irq.h>
#include<kernel/task/context.h>
#include<kernel/task/exec.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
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
	extern bool syscall_handle(cpu_context*ctx);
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
	if(!(cause&RISCV_SCAUSE_INTR)){
		#if defined(CONFIG_MM_SELFTEST)&&__riscv_xlen==64
		extern bool riscv_tlb_test_fault(cpu_context*context);
		if(riscv_tlb_test_fault(ctx))return;
		#endif
		if(syscall_handle(ctx)){
			if(ctx->riscv.pc==ctx->riscv.sepc)ctx->riscv.pc+=4;
			return;
		}
		if(mm_handle_fault(ctx))return;
		if(user&&task_current()&&exec_task_fault(task_current(),ctx))return;
		fatal_trap(ctx,cause,ctx->riscv.stval);
	}
	if((cause&RISCV_SCAUSE_MASK)==5)
		clockevent_handle_irq();
	else if((cause&RISCV_SCAUSE_MASK)==1)
		riscv_tlb_ipi();
	else if((cause&RISCV_SCAUSE_INTR)!=0)
		irq_handle(ctx);
}
