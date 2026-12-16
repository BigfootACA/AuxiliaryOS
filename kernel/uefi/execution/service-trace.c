/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"service-trace.h"
#include"execution-private.h"
#include<stdio.h>
#include<value.h>
#include<kernel/core/cmdline.h>
#include<kernel/mm/inventory.h>
#include<kernel/time/timer.h>
#include<platform.h>
#if defined(__aarch64__)
#include"arm64/cpu-state.h"
#include"arm64/el1-private.h"
#endif

#if defined(HAVE_cpu_context_aarch64)
extern bool arm64_trap_timing;
extern void arm64_trap_timing_take(uint64_t out[4]);
#endif

static bool trace_enabled;
static bool trace_errors;

REGISTER_CMDLINE(efi_trace){
	.key="efi_trace",
	.type=cmd_cb_bool,
	.target.boolean=&trace_enabled,
	.val_len=sizeof(trace_enabled),
};

/* Logs failing service calls, unexpected exceptions and a periodic
 * activity summary; for loaders that hide why they stall or fail. */
REGISTER_CMDLINE(efi_trace_errors){
	.key="efi_trace_errors",
	.type=cmd_cb_bool,
	.target.boolean=&trace_errors,
	.val_len=sizeof(trace_errors),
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
	record->timestamp=timer_read_milliseconds();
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
		.pstate=cpu->spsr,
		.esr=cpu->esr,
		.service=(efi_service_id)cpu->x8,
	};
#if defined(__aarch64__)
	if(image->el1){
		record.pstate=image->el1->state.pstate;
		if(!image->el1->native){
			virt_engine_info info;
			if(!virt_vm_get_info(image->el1->domain->vm,&info))record.engine=info.kind;
		}
	}
#endif
	memcpy(record.arguments,cpu->gregs,sizeof(record.arguments));
	return record;
}
#endif

efi_service_trace_call efi_service_trace_enter(efi_execution*image,task*owner,const cpu_context*context){
	efi_service_trace_call call={0};
#if defined(HAVE_cpu_context_aarch64)
	if(trace_errors)arm64_trap_timing=true;
	if(!(trace_enabled||trace_errors)||!image||!owner||!context||context->arch!=ARCH_ARM64)return call;
	const cpu_context_aarch64*cpu=&context->arm64;
	if((cpu->esr&UINT16_MAX)!=EFI_SVC_IMMEDIATE||cpu->x8>=EFI_SVC_COUNT)return call;
	efi_service_trace_record record=snapshot(image,owner,cpu);
	variable_name(image,&record,cpu);
	call.sequence=trace_enabled?append(&record):UINT64_MAX;
	call.pc=record.pc;
	call.service=record.service;
	memcpy(call.arguments,record.arguments,sizeof(call.arguments));
	call.provider=cpu->x9;
	call.method=cpu->x10;
	uint64_t guid=0;
	switch(record.service){
		case EFI_SVC_LOCATE_HANDLE:case EFI_SVC_LOCATE_HANDLE_BUFFER:
		case EFI_SVC_HANDLE_PROTOCOL:case EFI_SVC_OPEN_PROTOCOL:guid=cpu->x1;break;
		case EFI_SVC_LOCATE_PROTOCOL:guid=cpu->x0;break;
		default:break;
	}
	if(guid)(void)mm_copy_from_user(image->domain->mm,call.guid,guid,sizeof(call.guid));
#else
	(void)image;
	(void)owner;
	(void)context;
#endif
	return call;
}

#if defined(HAVE_cpu_context_aarch64)
#define TRACE_SUMMARY_SECONDS 5U

static uint64_t summary_calls[EFI_SVC_COUNT];
static uint64_t summary_events[EFI_TRACE_EVENT_COUNT];
static uint64_t summary_last_pc[EFI_TRACE_EVENT_COUNT];
static uint64_t summary_last_caller;
static uint64_t summary_deadline;
static uint32_t summary_instruction[32];
static bool summary_patched[32];
static uint64_t summary_instruction_count[32];
static uint64_t summary_instruction_ticks[32];
static uint64_t summary_at_min=UINT64_MAX,summary_at_max;

/* Logs which services and traps a busy Runtime used since the last summary. */
static void summary(void){
	uint64_t now=arm_read_cntvct(),frequency=arm_read_cntfrq();
	uint64_t deadline=__atomic_load_n(&summary_deadline,__ATOMIC_RELAXED);
	if(now<deadline||!__atomic_compare_exchange_n(
		&summary_deadline,&deadline,now+frequency*TRACE_SUMMARY_SECONDS,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED
	))return;
	char text[256];
	size_t used=0;
	for(unsigned i=0;i<EFI_SVC_COUNT&&used<sizeof(text);i++){
		uint64_t count=__atomic_exchange_n(&summary_calls[i],0,__ATOMIC_RELAXED);
		if(count)used+=snprintf(text+used,sizeof(text)-used," %u:%llu",i,(unsigned long long)count);
	}
	uint64_t timing[4];
	arm64_trap_timing_take(timing);
	if(timing[0])log_info(
		"EFI trap timing: %llu traps, per trap %lluns dispatch, %lluns return, %lluns outside",
		(unsigned long long)timing[0],(unsigned long long)(timing[1]*1000000000/frequency/timing[0]),
		(unsigned long long)(timing[2]*1000000000/frequency/timing[0]),
		(unsigned long long)(timing[3]*1000000000/frequency/timing[0])
	);
	uint64_t registers=__atomic_exchange_n(&summary_events[EFI_TRACE_EVENT_REGISTER],0,__ATOMIC_RELAXED);
	uint64_t faults=__atomic_exchange_n(&summary_events[EFI_TRACE_EVENT_MEMORY_FAULT],0,__ATOMIC_RELAXED);
	/* One line per trapped encoding keeps every kind visible. */
	for(unsigned i=0;i<ARRAY_SIZE(summary_instruction);i++){
		uint64_t count=__atomic_exchange_n(&summary_instruction_count[i],0,__ATOMIC_RELAXED);
		uint64_t ticks=__atomic_exchange_n(&summary_instruction_ticks[i],0,__ATOMIC_RELAXED);
		if(count)log_verb(
			"EFI trap %08x%s: %llu, %lluus",summary_instruction[i],summary_patched[i]?" patched":"",
			(unsigned long long)count,(unsigned long long)(ticks*1000000/frequency)
		);
		summary_instruction[i]=0;
		summary_patched[i]=false;
	}
	if(used<sizeof(text)&&summary_at_max)used+=snprintf(
		text+used,sizeof(text)-used," AT %#llx-%#llx",(unsigned long long)summary_at_min,(unsigned long long)summary_at_max
	);
	summary_at_min=UINT64_MAX;
	summary_at_max=0;
	if(!used&&!registers&&!faults)return;
	log_verb(
		"EFI activity: services%s; caller %#llx; register traps %llu at %#llx; memory faults %llu at %#llx",
		used?text:" none",(unsigned long long)summary_last_caller,
		(unsigned long long)registers,(unsigned long long)summary_last_pc[EFI_TRACE_EVENT_REGISTER],
		(unsigned long long)faults,(unsigned long long)summary_last_pc[EFI_TRACE_EVENT_MEMORY_FAULT]
	);
}
#endif

#if defined(HAVE_cpu_context_aarch64)
static void count_instruction(uint32_t instruction,bool patched,uint64_t x0,uint64_t ticks){
	for(unsigned i=0;i<ARRAY_SIZE(summary_instruction);i++){
		if(summary_instruction[i]&&(summary_instruction[i]!=instruction||summary_patched[i]!=patched))continue;
		summary_instruction[i]=instruction;
		summary_patched[i]=patched;
		summary_instruction_count[i]++;
		summary_instruction_ticks[i]+=ticks;
		break;
	}
	if((instruction&0xffffffe0U)==0xd5087800U){
		if(x0<summary_at_min)summary_at_min=x0;
		if(x0>summary_at_max)summary_at_max=x0;
	}
}
#endif

void efi_service_trace_patched(const cpu_context*context,uint32_t instruction,uint64_t ticks){
#if defined(HAVE_cpu_context_aarch64)
	if(!trace_errors||!context||context->arch!=ARCH_ARM64)return;
	__atomic_add_fetch(&summary_events[EFI_TRACE_EVENT_REGISTER],1,__ATOMIC_RELAXED);
	summary_last_pc[EFI_TRACE_EVENT_REGISTER]=context->arm64.elr;
	count_instruction(instruction,true,context->arm64.x0,ticks);
	summary();
#else
	(void)context;
	(void)instruction;
	(void)ticks;
#endif
}

void efi_service_trace_count(efi_execution*image,efi_service_trace_event event,const cpu_context*context,uint64_t pc,uint64_t ticks){
#if defined(HAVE_cpu_context_aarch64)
	if(!trace_errors||event>=EFI_TRACE_EVENT_COUNT||!context||context->arch!=ARCH_ARM64)return;
	__atomic_add_fetch(&summary_events[event],1,__ATOMIC_RELAXED);
	summary_last_pc[event]=context->arm64.elr;
	uint32_t instruction=0;
	if(event==EFI_TRACE_EVENT_REGISTER&&!efi_arm64_cpu_fetch_instruction(image,pc,&instruction)&&instruction)
		count_instruction(instruction,false,context->arm64.x0,ticks);
	summary();
#else
	(void)image;
	(void)event;
	(void)context;
	(void)pc;
	(void)ticks;
#endif
}

void efi_service_trace_exception(efi_execution*image,const cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	if(!trace_errors||!image||!context||context->arch!=ARCH_ARM64)return;
	const cpu_context_aarch64*cpu=&context->arm64;
	uint32_t instruction=0;
	(void)efi_arm64_cpu_fetch_instruction(image,cpu->elr,&instruction);
	log_verb(
		"EFI runtime %llu exception: ESR %#llx FAR %#llx PC %#llx LR %#llx instruction %#x",
		(unsigned long long)image->domain->id,(unsigned long long)cpu->esr,
		(unsigned long long)cpu->far,(unsigned long long)cpu->elr,
		(unsigned long long)cpu->lr,instruction
	);
#else
	(void)image;
	(void)context;
#endif
}

void efi_service_trace_return(efi_service_trace_call call,efi_execution*image,task*owner,const cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	if(!call.sequence)return;
	efi_service_trace_record record=snapshot(image,owner,&context->arm64);
	if(trace_errors&&call.service<EFI_SVC_COUNT){
		__atomic_add_fetch(&summary_calls[call.service],1,__ATOMIC_RELAXED);
		summary_last_caller=record.lr;
		summary();
	}
	efi_status result=record.arguments[0];
	/* Sizing and polling misses are routine; they would flood the log. */
	if(trace_errors&&(result>>63)&&result!=EFI_BUFFER_TOO_SMALL&&result!=EFI_NOT_READY){
		char detail[64]="";
		const uint8_t*g=call.guid;
		if(call.service==EFI_SVC_ALLOCATE_PAGES&&call.has_allocation_address)snprintf(
			detail,sizeof(detail)," %s=%#llx pages=%llu",
			call.arguments[0]==allocate_max_address?"maximum":"address",
			(unsigned long long)call.allocation_address,
			(unsigned long long)call.arguments[2]
		);
		else if(call.service==EFI_SVC_PROVIDER_METHOD)snprintf(
			detail,sizeof(detail)," provider %llu method %llu",
			(unsigned long long)call.provider,(unsigned long long)call.method
		);
		else for(size_t i=0;i<sizeof(call.guid);i++)if(g[i]){
			snprintf(
				detail,sizeof(detail)," GUID %02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
				g[3],g[2],g[1],g[0],g[5],g[4],g[7],g[6],g[8],g[9],g[10],g[11],g[12],g[13],g[14],g[15]
			);
			break;
		}
		log_verb(
			"EFI runtime %llu service %u failed: status %#llx, arguments %#llx %#llx %#llx %#llx, caller %#llx%s",
			(unsigned long long)record.domain,(unsigned int)call.service,(unsigned long long)record.arguments[0],
			(unsigned long long)call.arguments[0],(unsigned long long)call.arguments[1],
			(unsigned long long)call.arguments[2],(unsigned long long)call.arguments[3],
			(unsigned long long)record.lr,detail
		);
	}
	if(call.sequence==UINT64_MAX)return;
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
	/* A refused ExitBootServices is otherwise only visible to a debugger. A
	 * map request refused without an error is the protocol itself: the loader
	 * fetches a fresh map and calls again. */
	if(image&&status!=EFI_SUCCESS&&(error||stage!=EFI_HANDOFF_TRACE_REQUEST_MAP)){
		if(error)
			log_warn("EFI runtime %llu ExitBootServices stage %u failed: status %#llx, %s",
				(unsigned long long)image->domain->id,(unsigned int)stage,
				(unsigned long long)status,strerror(error));
		else
			log_warn("EFI runtime %llu ExitBootServices stage %u failed: status %#llx",
				(unsigned long long)image->domain->id,(unsigned int)stage,
				(unsigned long long)status);
	}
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

int efi_service_trace_latest_call(uint64_t domain,pid_t task,efi_service_trace_record*record){
	if(!record||!domain||task<=0)return EINVAL;
#if defined(HAVE_cpu_context_aarch64)
	uintn_t flags=spinlock_lock_irqsave(&trace_lock);
	uint64_t first=trace_sequence>EFI_SERVICE_TRACE_CAPACITY?trace_sequence-EFI_SERVICE_TRACE_CAPACITY:0;
	int error=ENOENT;
	for(uint64_t sequence=trace_sequence;sequence>first;sequence--){
		const volatile efi_service_trace_record*entry=&trace_records[(sequence-1)%EFI_SERVICE_TRACE_CAPACITY];
		if(entry->domain!=domain||entry->task!=(uint64_t)task||entry->phase==EFI_SERVICE_TRACE_HANDOFF)continue;
		*record=*entry;
		error=0;
		break;
	}
	spinlock_unlock_irqrestore(&trace_lock,flags);
	return error;
#else
	return ENOTSUP;
#endif
}
