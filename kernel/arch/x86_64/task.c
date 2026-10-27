/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<context.h>
#include<platform.h>
#include<tls.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/syscall.h>
#include<kernel/mm/vma.h>

void arch_task_init_context(cpu_context*ctx){
	memzero(ctx,CPU_CONTEXT_FRAME_SIZE);
	ctx->arch=ARCH_X86_64;
	ctx->size=sizeof(ctx->x86_64);
	ctx->x86_64.rflags=0x202;
	*(uint16_t*)&ctx->x86_64.fx[0]=0x37f;
	*(uint32_t*)&ctx->x86_64.fx[24]=0x1f80;
}

uintn_t arch_task_irq_flags(const cpu_context*ctx){return ctx?ctx->x86_64.rflags:0;}
uintn_t arch_task_context_sp(const cpu_context*ctx){return ctx?ctx->x86_64.rsp:0;}

int arch_task_init_kernel(task*t,char*name,runnable_t*entry,void*arg){
	(void)name;(void)entry;(void)arg;
	if(!t||!t->stack||t->stack_len<PAGE_SIZE)RET(EINVAL);
	arch_task_init_context(&t->ctx);
	/* SysV function entry is 8 modulo 16; the C trampoline never returns. */
	t->ctx.x86_64.rsp=round_down((uintn_t)t->stack+t->stack_len,16)-8;
	*(uintn_t*)t->ctx.x86_64.rsp=0;
	t->ctx.x86_64.rip=(uintn_t)task_entry_trampoline;
	return 0;
}

bool arch_task_user_tls_valid(uintn_t address){
	return !address||(address>=VIRT_USER_START&&address<VIRT_USER_END);
}

void arch_task_switch_user_tls(const task*t){
	extern void x86_set_kernel_stack(uintn_t top);
	PANIC_IF(t&&!arch_task_user_tls_valid(t->user_tls),"invalid saved x86 TLS base");
	if(t&&t->stack)x86_set_kernel_stack(round_down((uintn_t)t->stack+t->stack_len,16));
	x86_write_msr(MSR_FS_BASE,t&&t->scope==TASK_USER?t->user_tls:0);
}

static intn_t sys_arch_prctl(
	uintn_t code,uintn_t address,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	task*t=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t||t->scope!=TASK_USER)return -ESRCH;
	switch(code){
	case ARCH_SET_FS:
		if(!arch_task_user_tls_valid(address))return -EPERM;
		t->user_tls=address;
		arch_task_switch_user_tls(t);
		return 0;
	case ARCH_GET_FS:
		if(address<VIRT_USER_START||address>VIRT_USER_END-sizeof(t->user_tls))return -EFAULT;
		return mm_copy_to_user(t->mm,address,&t->user_tls,sizeof(t->user_tls))?-EFAULT:0;
	default:return -EINVAL;
	}
}
REGISTER_SYSCALL(arch_prctl,SYS_arch_prctl,"arch_prctl",sys_arch_prctl);
