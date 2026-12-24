/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Page fault classification and dispatch
 *
 * trap_handler() calls mm_handle_fault() before it gives up and reports a
 * fatal exception. Everything here runs in exception context on the faulting
 * cpu, so it must not take a lock that the faulting code could already hold.
 * In practice that means it may only touch the page allocator and the
 * subsystem that owns the faulting address.
 *
 */

#define TAG "fault"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<platform.h>
// esr.h has to come before context.h, it is what gives cpu_context its
// decoded esr_data view
#if defined(__arm__)||defined(__aarch64__)
#include<reference/esr.h>
#endif
#include<context.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/task/context.h>
#include<kernel/mm/page.h>
#include<kernel/mm/fault.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/task.h>
#include<kernel/mm/vma.h>
#include<kernel/task/exec.h>
#if defined(HAVE_cpu_context_riscv)
#include<mmu.h>
#endif

static uint64_t fault_count=0;

uint64_t mm_fault_count(void){
	return fault_count;
}

// turn a fault status code into the class the handlers care about
#if defined(__arm__)||defined(__aarch64__)
static fault_kind fsc_to_kind(esr_iss_fsc fsc){
	switch(fsc){
		case ESR_ISS_FSC_TRANSLATE_L0:
		case ESR_ISS_FSC_TRANSLATE_L1:
		case ESR_ISS_FSC_TRANSLATE_L2:
		case ESR_ISS_FSC_TRANSLATE_L3:
			return FAULT_TRANSLATION;
		case ESR_ISS_FSC_ACCESS_FLAG_L0:
		case ESR_ISS_FSC_ACCESS_FLAG_L1:
		case ESR_ISS_FSC_ACCESS_FLAG_L2:
		case ESR_ISS_FSC_ACCESS_FLAG_L3:
			return FAULT_ACCESS_FLAG;
		case ESR_ISS_FSC_PERMISSION_L0:
		case ESR_ISS_FSC_PERMISSION_L1:
		case ESR_ISS_FSC_PERMISSION_L2:
		case ESR_ISS_FSC_PERMISSION_L3:
			return FAULT_PERMISSION;
		default:
			return FAULT_OTHER;
	}
}
#endif

#if defined(HAVE_cpu_context_arm)
#define ARM_VECTOR_PREFETCH_ABORT 3
#define ARM_VECTOR_DATA_ABORT     4
#define ARM_FSR_LPAE              BIT(9)
#define ARM_FSR_WRITE             BIT(11)

static fault_kind arm_fsr_to_kind(uint32_t fsr){
	uint32_t status;
	if(fsr&ARM_FSR_LPAE)
		return fsc_to_kind((esr_iss_fsc)(fsr&0x3f));
	/* Short-descriptor FS[4] is bit 10; FS[3:0] are bits 3:0. */
	status=(fsr&0xf)|((fsr>>6)&0x10);
	switch(status){
		case 0x5:
		case 0x7:return FAULT_TRANSLATION;
		case 0x3:
		case 0x6:return FAULT_ACCESS_FLAG;
		case 0xd:
		case 0xf:return FAULT_PERMISSION;
		default:return FAULT_OTHER;
	}
}

static bool classify_arm(cpu_context*ctx,fault_info*fi){
	cpu_context_arm*cpu=&ctx->arm;
	switch(cpu->vector){
		case ARM_VECTOR_DATA_ABORT:
			fi->write=(cpu->fsr&ARM_FSR_WRITE)!=0;
			break;
		case ARM_VECTOR_PREFETCH_ABORT:
			fi->exec=true;
			break;
		default:return false;
	}
	fi->user=(cpu->cpsr&ARM_CPSR_MODE_MASK)==ARM_CPSR_MODE_USR;
	fi->addr=cpu->far;
	fi->pc=cpu->pc;
	fi->kind=arm_fsr_to_kind(cpu->fsr);
	return true;
}
#endif

#if defined(HAVE_cpu_context_aarch64)
static bool classify_aarch64(cpu_context*ctx,fault_info*fi){
	esr_iss_fsc fsc;
	cpu_context_aarch64*cpu=&ctx->arm64;
	switch(cpu->esr_data.EC){
		case ESR_EC_LOW_EL_DATA_ABRT:
			fi->user=true;
			// fallthrough
		case ESR_EC_CUR_EL_DATA_ABRT:
			fsc=cpu->esr_data.ISS.data_abrt.DFSC;
			/* Cache maintenance always reports a write, but only needs to read. */
			fi->write=cpu->esr_data.ISS.data_abrt.WnR&&!cpu->esr_data.ISS.data_abrt.CM;
		break;
		case ESR_EC_LOW_EL_INS_ABRT:
			fi->user=true;
			// fallthrough
		case ESR_EC_CUR_EL_INS_ABRT:
			fsc=cpu->esr_data.ISS.ins_abrt.IFSC;
			fi->exec=true;
		break;
		default:return false;
	}
	/* FAR is valid for every fault kind handled below. */
	fi->addr=cpu->far;
	fi->pc=cpu->elr;
	fi->kind=fsc_to_kind(fsc);
	return true;
}
#endif

/*
 * Decode an abort into fault_info. Returns false when the exception is not an
 * abort at all, in which case there is nothing here to handle.
 */
static bool classify(cpu_context*ctx,fault_info*fi){
	memzero(fi,sizeof(fault_info));
	switch(ctx->arch){
		#if defined(HAVE_cpu_context_arm)
		case ARCH_ARM:return classify_arm(ctx,fi);
		#endif
		#if defined(HAVE_cpu_context_aarch64)
		case ARCH_ARM64:return classify_aarch64(ctx,fi);
		#endif
		#if defined(HAVE_cpu_context_x86_64)
		case ARCH_X86_64:{
			cpu_context_x86_64*cpu=&ctx->x86_64;
			if(cpu->vector!=14)return false;
			fi->addr=cpu->cr2,fi->pc=cpu->rip;
			fi->write=(cpu->error&BIT(1))!=0;
			fi->user=(cpu->cs&3)==3;
			fi->exec=(cpu->error&BIT(4))!=0;
			fi->kind=cpu->error&BIT(3)?FAULT_OTHER:
				cpu->error&BIT(0)?FAULT_PERMISSION:FAULT_TRANSLATION;
			return true;
		}
		#endif
		#if defined(HAVE_cpu_context_riscv)
		case ARCH_RISCV32:
		case ARCH_RISCV64:{
			cpu_context_riscv*cpu=&ctx->riscv;
			mm_struct*mm;
			table_desc*leaf=NULL;
			uintn_t cause=cpu->scause;
			if(cause&BIT(sizeof(uintn_t)*8-1))return false;
			cause&=BITMASK(sizeof(uintn_t)*8-1);
			if(cause!=12&&cause!=13&&cause!=15)return false;
			fi->addr=cpu->stval,fi->pc=cpu->sepc;
			fi->write=cause==15,fi->exec=cause==12;
			fi->user=!(cpu->sstatus&BIT(8));
			if(fi->user&&(mm=task_current()?task_current()->mm:NULL)){
				leaf=mmu_lookup_map_in(mm->root,fi->addr,NULL);
				/* U-mode cannot use a leaf without U; back it as a user page. */
				if(leaf&&!leaf->user)leaf=NULL;
			}
			/* RISC-V reports both a missing leaf and a denied access alike. */
			fi->kind=leaf?FAULT_PERMISSION:FAULT_TRANSLATION;
			return true;
		}
		#endif
		default:return false;
	}
}

bool mm_handle_fault(cpu_context*ctx){
	fault_info fi;
	if(unlikely(!ctx))return false;
	if(!classify(ctx,&fi))return false;
	// a fault we cannot even classify is never silently swallowed
	if(fi.kind==FAULT_OTHER)return false;
	if(fi.user&&exec_task_memory_fault(task_current(),ctx))return true;
	// the kernel vmalloc window populates itself on first touch
	if(mm_vmalloc_fault(&fi)){
		fault_count++;
		return true;
	}
	// a user address is resolved against the faulting task's address space
	if(mm_user_fault(&fi)){
		fault_count++;
		return true;
	}
	return false;
}
