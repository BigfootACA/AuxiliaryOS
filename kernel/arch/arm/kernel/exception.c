/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv7 exception dispatch
 *
 */

#define TAG "exception"
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<implement.h>
#include<limits.h>
#include<list.h>
#include<platform.h>
#include<context.h>
#include<kernel/core/log.h>
#include<kernel/task/context.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/fault.h>
#include<kernel/task/task.h>
#include<kernel/task/signal.h>
#include<kernel/core/irq.h>
#include<kernel/task/syscall.h>
#include"exception.h"

static_assert(ARCH_ARM==ARM_EXC_ARCH,"ARM architecture tag mismatch");
static_assert(sizeof(cpu_context_arm)==ARM_EXC_CONTEXT_SIZE,"ARM context size mismatch");
static_assert(CPU_CONTEXT_FRAME_SIZE==ARM_EXC_FRAME_SIZE,"ARM exception frame size mismatch");
static_assert(offsetof(cpu_context,arm.r0)==CTX_OFF_R(0),"ARM r0 offset mismatch");
static_assert(offsetof(cpu_context,arm.sp)==CTX_OFF_SP,"ARM sp offset mismatch");
static_assert(offsetof(cpu_context,arm.lr)==CTX_OFF_LR,"ARM lr offset mismatch");
static_assert(offsetof(cpu_context,arm.pc)==CTX_OFF_PC,"ARM pc offset mismatch");
static_assert(offsetof(cpu_context,arm.cpsr)==CTX_OFF_CPSR,"ARM cpsr offset mismatch");
static_assert(offsetof(cpu_context,arm.far)==CTX_OFF_FAR,"ARM far offset mismatch");
static_assert(offsetof(cpu_context,arm.fsr)==CTX_OFF_FSR,"ARM fsr offset mismatch");
static_assert(offsetof(cpu_context,arm.vector)==CTX_OFF_VECTOR,"ARM vector offset mismatch");
static_assert(offsetof(cpu_context,arm.vfp)==CTX_OFF_VFP,"ARM VFP offset mismatch");
static_assert(offsetof(cpu_context,arm.fpscr)==CTX_OFF_FPSCR,"ARM FPSCR offset mismatch");
static_assert(ARM_EXC_TEMP_REGS==ARM_EXC_FRAME_SIZE+ARM_EXC_ALIGN_PAD,"ARM temporary register offset mismatch");
static_assert(ARM_EXC_SAVED_PC==ARM_EXC_TEMP_REGS+13*sizeof(uint32_t),"ARM saved pc offset mismatch");
static_assert(ARM_EXC_SAVED_CPSR==ARM_EXC_SAVED_PC+sizeof(uint32_t),"ARM saved cpsr offset mismatch");
static_assert(ARM_EXC_ORIGINAL_SVC_SP==ARM_EXC_SAVED_CPSR+sizeof(uint32_t),"ARM SVC stack offset mismatch");
static_assert(ARM_EXC_RFE_SKIP==ARM_EXC_SAVED_PC-(CTX_OFF_R(0)+13*sizeof(uint32_t)),"ARM RFE offset mismatch");

static const char*exception_name(uint32_t vector){
	switch(vector){
		case ARM_EXC_RESET:return "reset";
		case ARM_EXC_UNDEFINED:return "undefined instruction";
		case ARM_EXC_SVC:return "supervisor call";
		case ARM_EXC_PREFETCH:return "prefetch abort";
		case ARM_EXC_DATA:return "data abort";
		case ARM_EXC_RESERVED:return "reserved vector";
		case ARM_EXC_IRQ:return "IRQ";
		case ARM_EXC_FIQ:return "FIQ";
		default:return "unknown";
	}
}

static bool exception_from_user(const cpu_context_arm*cpu){
	return (cpu->cpsr&ARM_CPSR_MODE_MASK)==ARM_MODE_USR;
}

/* LPAE uses the long-descriptor fault status in DFSR/IFSR bits [5:0]. */
static uint32_t fault_status(const cpu_context_arm*cpu){
	return cpu->fsr&0x3f;
}

static bool fault_is_permission(const cpu_context_arm*cpu){
	uint32_t fs=fault_status(cpu);
	return fs>=0xd&&fs<=0xf;
}

static noreturn void fatal_exception(uint32_t vector,cpu_context*ctx){
	cpu_context_arm*cpu=&ctx->arm;
	static unsigned crash;
	if(unlikely(++crash>1)){
		arch_set_boot_status(BOOT_STATUS_REC_EXCEPTION);
		cpu_freeze();
	}
	__memset_fallback(&last_crash,0,sizeof(last_crash));
	__memcpy_fallback(&last_crash,ctx,CPU_CONTEXT_FRAME_SIZE);
	/* Fatal diagnostics precede panic_stop; other CPUs must retain locking. */
	libc_implement_init_fallback();
	cpu_send();
	log_feature_disable(LOG_FEATURE_FAST_FLUSH);
	log_emerg("--------------------------------");
	log_emerg("Unhandled ARM %s",exception_name(vector));
	log_emerg(
		"PC 0x%08"FMT_H32" CPSR 0x%08"FMT_H32" SP 0x%08"FMT_H32" LR 0x%08"FMT_H32,
		cpu->pc,cpu->cpsr,cpu->sp,cpu->lr
	);
	log_emerg(
		"FAR 0x%08"FMT_H32" FSR 0x%08"FMT_H32" vector %"FMT_U32,
		cpu->far,cpu->fsr,vector
	);
	panic_advance(0,false,"Unhandled ARM exception");
}

static bool user_fault(uint32_t vector,cpu_context*ctx){
	int sig,code;
	task*t;
	cpu_context_arm*cpu=&ctx->arm;
	if(!exception_from_user(cpu))return false;
	if(!(t=task_current())||!t->mm)return false;
	/* Linux's fixed TLS helper is outside the TTBR0 user address range. */
	if(vector==ARM_EXC_PREFETCH&&cpu->pc==0xffff0fe0){
		cpu->r0=(uint32_t)t->user_tls;
		cpu->pc=cpu->lr&~1U;
		cpu->cpsr=(cpu->cpsr&~ARM_CPSR_T)|(cpu->lr&1?ARM_CPSR_T:0);
		return true;
	}
	switch(vector){
		case ARM_EXC_UNDEFINED:
			sig=SIGILL,code=ILL_ILLOPC;
			break;
		case ARM_EXC_PREFETCH:
		case ARM_EXC_DATA:
			sig=SIGSEGV;
			code=fault_is_permission(cpu)?SEGV_ACCERR:SEGV_MAPERR;
			break;
		default:return false;
	}
	log_error(
		"task %"FMT_32" (%s) took %s at 0x%08"FMT_H32" accessing 0x%08"FMT_H32,
		t->pid,t->name?:"(unnamed)",exception_name(vector),cpu->pc,cpu->far
	);
	signal_raise(sig,code,vector==ARM_EXC_UNDEFINED?cpu->pc:cpu->far);
	return true;
}

static void dispatch_exception(uint32_t vector,cpu_context*ctx){
	switch(vector){
		case ARM_EXC_IRQ:
		case ARM_EXC_FIQ:
			irq_handle(ctx);
			return;
		case ARM_EXC_SVC:
			if(exception_from_user(&ctx->arm)&&syscall_handle(ctx))return;
			break;
		case ARM_EXC_PREFETCH:
		case ARM_EXC_DATA:
			if(mm_handle_fault(ctx))return;
			if(user_fault(vector,ctx))return;
			break;
		case ARM_EXC_UNDEFINED:
			if(user_fault(vector,ctx))return;
			break;
		default:break;
	}
	fatal_exception(vector,ctx);
}

static void exception_exit_to_user(cpu_context*ctx){
	task*t;
	while((t=task_current())&&t->need_resched){
		t->need_resched=false;
		schedule();
	}
	signal_deliver(ctx);
	signal_restore_deferred_mask(task_current());
	syscall_restart_finish(task_current(),ctx);
}

void arm_exception_handler(uint32_t vector,cpu_context*ctx){
	if(unlikely(
		!ctx||ctx->arch!=ARCH_ARM||ctx->size!=sizeof(cpu_context_arm)||
		ctx->arm.vector!=vector
	)){
		arch_set_boot_status(BOOT_STATUS_BAD_EXCEPTION);
		cpu_freeze();
	}
	/* Only user and SVC contexts can be represented by this first backend. */
	if(unlikely(
		(ctx->arm.cpsr&ARM_CPSR_MODE_MASK)!=ARM_MODE_USR&&
		(ctx->arm.cpsr&ARM_CPSR_MODE_MASK)!=ARM_MODE_SVC
	))fatal_exception(vector,ctx);
	if(exception_from_user(&ctx->arm)){
		task*current=task_current();
		if(current&&current->scope==TASK_USER){
			current->user_frame=ctx;
			current->user_tls=arm_read_tpidr();
		}
	}
	dispatch_exception(vector,ctx);
	if(exception_from_user(&ctx->arm))exception_exit_to_user(ctx);
}
