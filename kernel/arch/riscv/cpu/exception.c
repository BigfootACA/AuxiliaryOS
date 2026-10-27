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

static void fatal_trap(cpu_context*ctx,uintn_t cause,uintn_t value){
	log_emerg(
		"Unhandled CPU Exception cause=0x%"FMT_H64" pc=0x%"FMT_H64
		" value=0x%"FMT_H64,(uint64_t)cause,(uint64_t)ctx->riscv.pc,
		(uint64_t)value
	);
	panic_advance(0,false,"Unhandled CPU Exception");
}

void arch_trap_handler(cpu_context*ctx,uintn_t cause){
	extern bool syscall_handle(cpu_context*ctx);
	extern bool mm_handle_fault(cpu_context*ctx);
	extern void irq_handle(cpu_context*ctx);
	bool user=!!(ctx->riscv.sstatus&RISCV_SSTATUS_SPP)==false;
	if(!(cause&RISCV_SCAUSE_INTR)){
		if(syscall_handle(ctx))return;
		if(mm_handle_fault(ctx))return;
		if(user&&task_current()&&exec_task_fault(task_current(),ctx))return;
		fatal_trap(ctx,cause,ctx->riscv.stval);
	}
	if((cause&RISCV_SCAUSE_MASK)==5)
		sched_tick();
	else if((cause&RISCV_SCAUSE_INTR)!=0)
		irq_handle(ctx);
}
