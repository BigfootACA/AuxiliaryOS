#include<defines.h>
#include<string.h>
#include<kernel/task/context.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<platform.h>
void arch_task_init_context(cpu_context *ctx)
{
	if (!ctx)
		return;
	memset(ctx, 0, sizeof(cpu_context));
	ctx->arch = sizeof(uintn_t) == 4 ? ARCH_RISCV32 : ARCH_RISCV64;
	ctx->size = sizeof(cpu_context_riscv);
	ctx->riscv.sstatus = RISCV_SSTATUS_SIE;
}
uintn_t arch_task_irq_flags(const cpu_context*ctx){return ctx?ctx->riscv.sstatus:0;}
uintn_t arch_task_context_sp(const cpu_context*ctx){return ctx?ctx->riscv.sp:0;}
void arch_task_user_vector_enter(const task*t){(void)t;}
void arch_task_user_vector_exit(task*t){(void)t;}
void arch_task_user_vector_return(void){}
bool arch_task_sve_trap(task*t,cpu_context*ctx){(void)t;(void)ctx;return false;}
void arch_task_sve_disable(task*t){(void)t;}
bool arch_task_sve_active(const task*t){(void)t;return false;}
void arch_task_sve_copy_out(const task*t,void*p,void*f){(void)t;(void)p;(void)f;}
void arch_task_sve_copy_in(task*t,const void*p,const void*f){(void)t;(void)p;(void)f;}
void arch_task_switch_user_tls(const task*t){(void)t;}
int arch_task_init_kernel(task*task,char*name,runnable_t*entry,void*arg){
	(void)name;(void)entry;(void)arg;
	if(!task||!task->stack)return -22;
	arch_task_init_context(&task->ctx);
	task->ctx.riscv.sp=round_down((uintn_t)(task->stack+task->stack_len),16);
	task->ctx.riscv.pc=(uintn_t)task_entry_trampoline;
	task->ctx.riscv.gregs[1]=(uintn_t)task_entry_trampoline;
	return 0;
}
