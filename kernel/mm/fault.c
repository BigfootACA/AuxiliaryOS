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
#include<reference/esr.h>
#include<context.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>
#include<kernel/context.h>
#include<kernel/page.h>
#include<kernel/fault.h>
#include<kernel/spinlock.h>
#include<kernel/filesystem.h>
#include<kernel/task.h>
#include<kernel/vma.h>

static uint64_t fault_count=0;

uint64_t mm_fault_count(void){
	return fault_count;
}

// turn a fault status code into the class the handlers care about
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

/*
 * Decode an abort into fault_info. Returns false when the exception is not an
 * abort at all, in which case there is nothing here to handle.
 */
static bool classify(cpu_context*ctx,fault_info*fi){
	esr_iss_fsc fsc;
	cpu_context_aarch64*cpu=&ctx->arm64;
	memzero(fi,sizeof(fault_info));
	switch(cpu->esr_data.EC){
		case ESR_EC_LOW_EL_DATA_ABRT:
			fi->user=true;
			// fallthrough
		case ESR_EC_CUR_EL_DATA_ABRT:
			fsc=cpu->esr_data.ISS.data_abrt.DFSC;
			fi->write=cpu->esr_data.ISS.data_abrt.WnR;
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
	/*
	 * FAR_EL1 is architecturally valid for translation, access flag and
	 * permission faults; FnV only matters for a synchronous external
	 * abort, which classifies as FAULT_OTHER and is never handled here.
	 */
	fi->addr=cpu->far;
	fi->pc=cpu->elr;
	fi->kind=fsc_to_kind(fsc);
	return true;
}

bool mm_handle_fault(cpu_context*ctx){
	fault_info fi;
	if(unlikely(!ctx||ctx->arch!=ARCH_ARM64))return false;
	if(!classify(ctx,&fi))return false;
	// a fault we cannot even classify is never silently swallowed
	if(fi.kind==FAULT_OTHER)return false;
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
