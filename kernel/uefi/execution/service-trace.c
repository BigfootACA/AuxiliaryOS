/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"service-trace.h"
#include"execution-private.h"
#include<value.h>
#include<kernel/core/cmdline.h>
#include<kernel/mm/inventory.h>

static bool trace_enabled;

REGISTER_CMDLINE(efi_trace){
	.key="efi_trace",
	.type=cmd_cb_bool,
	.target.boolean=&trace_enabled,
	.val_len=sizeof(trace_enabled),
};

#if defined(HAVE_cpu_context_aarch64)
static spinlock trace_lock=spinlock_initiator;
static uint64_t trace_sequence;
/* Debuggers observe this storage without a C reader; retain the writes in LTO. */
static volatile efi_service_trace_record trace_records[EFI_SERVICE_TRACE_CAPACITY];
/* Console/time polling must not evict the last boot-exit failure stages. */
static uint64_t handoff_trace_sequence;
static volatile efi_service_trace_record handoff_trace_records[EFI_HANDOFF_TRACE_CAPACITY];

static void variable_name(efi_execution*image,efi_service_trace_record*record,const cpu_context_aarch64*cpu){
	if(record->service!=EFI_SVC_GET_VARIABLE&&record->service!=EFI_SVC_SET_VARIABLE)return;
	for(size_t i=0;i+1<sizeof(record->variable_name);i++){
		char16 unit;
		if(cpu->x0>UINTN_MAX-i*sizeof(unit)||mm_copy_from_user(image->domain->mm,&unit,cpu->x0+i*sizeof(unit),sizeof(unit)))break;
		if(!unit)break;
		record->variable_name[i]=unit<128?(char)unit:'?';
	}
}

static uint64_t append(efi_service_trace_record*record){
	uintn_t flags=spinlock_lock_irqsave(&trace_lock);
	record->sequence=trace_sequence+1;
	if(record->phase==EFI_SERVICE_TRACE_ENTER)record->call=record->sequence;
	trace_records[(record->sequence-1)%EFI_SERVICE_TRACE_CAPACITY]=*record;
	if(record->phase==EFI_SERVICE_TRACE_HANDOFF){
		uint64_t sequence=handoff_trace_sequence+1;
		handoff_trace_records[(sequence-1)%EFI_HANDOFF_TRACE_CAPACITY]=*record;
		__atomic_store_n(&handoff_trace_sequence,sequence,__ATOMIC_RELEASE);
	}
	/* Publish the count after the payload, so a halted debugger never
	 * interprets an unfinished slot as the newest complete record. */
	__atomic_store_n(&trace_sequence,record->sequence,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&trace_lock,flags);
	return record->sequence;
}

static efi_service_trace_record snapshot(efi_execution*image,task*owner,const cpu_context_aarch64*cpu){
	efi_service_trace_record record={
		.domain=image->domain->id,
		.task=owner->pid,
		.image=image->current?image->current->base:0,
		.pc=cpu->elr,
		.lr=cpu->lr,
		.service=(efi_service_id)cpu->x8,
	};
	memcpy(record.arguments,cpu->gregs,sizeof(record.arguments));
	return record;
}
#endif

efi_service_trace_call efi_service_trace_enter(efi_execution*image,task*owner,const cpu_context*context){
	efi_service_trace_call call={0};
#if defined(HAVE_cpu_context_aarch64)
	if(!trace_enabled||!image||!owner||!context||context->arch!=ARCH_ARM64)return call;
	const cpu_context_aarch64*cpu=&context->arm64;
	if((cpu->esr&UINT16_MAX)!=EFI_SVC_IMMEDIATE||cpu->x8>=EFI_SVC_COUNT)return call;
	efi_service_trace_record record=snapshot(image,owner,cpu);
	variable_name(image,&record,cpu);
	call.sequence=append(&record);
	call.pc=record.pc;
	call.service=record.service;
#else
	(void)image;
	(void)owner;
	(void)context;
#endif
	return call;
}

void efi_service_trace_return(efi_service_trace_call call,efi_execution*image,task*owner,const cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	if(!call.sequence)return;
	efi_service_trace_record record=snapshot(image,owner,&context->arm64);
	record.call=call.sequence;
	record.phase=EFI_SERVICE_TRACE_RETURN;
	record.service=call.service;
	record.transitioned=call.pc!=record.pc;
	(void)append(&record);
#else
	(void)call;
	(void)image;
	(void)owner;
	(void)context;
#endif
}

void efi_service_trace_handoff(
	efi_execution*image,efi_service_trace_handoff_stage stage,
	efi_status status,int error,uint64_t key
){
#if defined(HAVE_cpu_context_aarch64)
	/* A refused ExitBootServices is otherwise only visible to a debugger. */
	if(image&&status!=EFI_SUCCESS)
		log_warn("EFI runtime %llu ExitBootServices stage %u failed: status %#llx, %s",
			(unsigned long long)image->domain->id,(unsigned int)stage,
			(unsigned long long)status,strerror(error));
	if(!image)return;
	task*owner=task_current();
	efi_service_trace_record record={
		.domain=image->domain->id,
		.task=owner?owner->pid:0,
		.image=image->current?image->current->base:0,
		.service=EFI_SVC_EXIT_BOOT_SERVICES,
		.phase=EFI_SERVICE_TRACE_HANDOFF,
		.handoff_stage=stage,
		.handoff_status=status,
		.handoff_error=error,
		.memory_map_key=key,
		.inventory_version=mm_inventory_version(),
	};
	(void)append(&record);
#else
	(void)image;
	(void)stage;
	(void)status;
	(void)error;
	(void)key;
#endif
}

void efi_service_trace_handoff_scheduler(efi_execution*image,sched_handoff*handoff,efi_status status,int error,uint64_t key){
#if defined(HAVE_cpu_context_aarch64)
	if(!image||!handoff)return;
	sched_handoff_info info={0};
	if(sched_handoff_query(handoff,&info))return;
	if (status != EFI_SUCCESS)
		log_warn("EFI runtime %llu ExitBootServices could not freeze tasks: %s, task %d reason %u, %zu/%zu frozen, %zu/%zu CPUs parked",
			 (unsigned long long)image->domain->id, strerror(error),
			 (int)info.blocking_task, (unsigned int)info.blocking_reason, info.frozen,
			 info.participants, info.parked_cpus, info.secondary_cpus);
	if(!trace_enabled)return;
	task*owner=task_current();
	efi_service_trace_record record={
		.domain=image->domain->id,
		.task=owner?owner->pid:0,
		.service=EFI_SVC_EXIT_BOOT_SERVICES,
		.phase=EFI_SERVICE_TRACE_HANDOFF,
		.handoff_stage=EFI_HANDOFF_TRACE_FREEZE_TASKS,
		.handoff_status=status,
		.handoff_error=error,
		.memory_map_key=key,
		.inventory_version=mm_inventory_version(),
		.blocking_task=info.blocking_task,
		.blocking_reason=info.blocking_reason,
	};
	(void)append(&record);
#else
	(void)image;
	(void)handoff;
	(void)status;
	(void)error;
	(void)key;
#endif
}

int efi_service_trace_latest_handoff(efi_service_trace_record*record){
	if(!record)return EINVAL;
#if defined(HAVE_cpu_context_aarch64)
	uintn_t flags=spinlock_lock_irqsave(&trace_lock);
	int error=ENOENT;
	if(handoff_trace_sequence){
		*record=handoff_trace_records[(handoff_trace_sequence-1)%EFI_HANDOFF_TRACE_CAPACITY];
		error=0;
	}
	spinlock_unlock_irqrestore(&trace_lock,flags);
	return error;
#else
	return ENOTSUP;
#endif
}
