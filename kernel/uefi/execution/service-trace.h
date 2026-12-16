/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_EXECUTION_SERVICE_TRACE_H
#define KERNEL_UEFI_EXECUTION_SERVICE_TRACE_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<context.h>
#include<kernel/task/context.h>
#include<kernel/task/handoff.h>
#include<kernel/virt/engine.h>
#include"service-id.h"

struct efi_execution;
struct task;

typedef enum efi_service_trace_phase{
	EFI_SERVICE_TRACE_ENTER,
	EFI_SERVICE_TRACE_RETURN,
	EFI_SERVICE_TRACE_HANDOFF,
}efi_service_trace_phase;

typedef enum efi_service_trace_handoff_stage{
	EFI_HANDOFF_TRACE_NONE,
	EFI_HANDOFF_TRACE_PREPARE_RUNTIME,
	EFI_HANDOFF_TRACE_CAPTURE_CONTEXT,
	EFI_HANDOFF_TRACE_HOLD_RUNTIME,
	EFI_HANDOFF_TRACE_HOLD_TRANSLATION,
	EFI_HANDOFF_TRACE_PREPARE_MACHINE,
	EFI_HANDOFF_TRACE_FREEZE_TASKS,
	EFI_HANDOFF_TRACE_REQUEST_MAP,
	EFI_HANDOFF_TRACE_FINAL_TRANSLATION,
	EFI_HANDOFF_TRACE_VALIDATE_CONTEXT,
	EFI_HANDOFF_TRACE_FINAL_MAP,
	EFI_HANDOFF_TRACE_DRAIN_DEVICES,
	EFI_HANDOFF_TRACE_ARM_RUNTIME,
	EFI_HANDOFF_TRACE_QUIESCE,
	EFI_HANDOFF_TRACE_COMMIT,
	EFI_HANDOFF_TRACE_VALIDATE_CALL,
	EFI_HANDOFF_TRACE_ENTER,
	EFI_HANDOFF_TRACE_PREPARE_CPUS,
	EFI_HANDOFF_TRACE_PREPARE_PROVIDERS,
	EFI_HANDOFF_TRACE_PREPARE_DEVICES,
	EFI_HANDOFF_TRACE_CAPTURE_INTERRUPTS,
	EFI_HANDOFF_TRACE_DRAIN_CALLBACKS,
	EFI_HANDOFF_TRACE_DRAIN_PROVIDERS,
	EFI_HANDOFF_TRACE_COMMIT_PROVIDERS,
	EFI_HANDOFF_TRACE_STOP_DMA,
	EFI_HANDOFF_TRACE_STOP_CPUS,
	EFI_HANDOFF_TRACE_STOP_INTERRUPTS,
	EFI_HANDOFF_TRACE_ACTIVATE_RUNTIME,
}efi_service_trace_handoff_stage;

typedef struct efi_service_trace_record{
	uint64_t sequence;
	uint64_t call;
	uint64_t domain;
	uint64_t task;
	uint64_t image;
	uint64_t pc;
	uint64_t lr;
	/* Physical exception origin, independent of emulated CurrentEL. */
	uint64_t pstate;
	uint64_t esr;
	virt_engine_kind engine;
	uint64_t arguments[11];
	efi_service_id service;
	efi_service_trace_phase phase;
	bool transitioned;
	char variable_name[48];
	efi_service_trace_handoff_stage handoff_stage;
	efi_status handoff_status;
	int handoff_error;
	uint64_t timestamp;
	uint64_t memory_map_key;
	uint64_t inventory_version;
	pid_t blocking_task;
	sched_handoff_blocking_reason blocking_reason;
}efi_service_trace_record;

typedef struct efi_service_trace_call{
	uint64_t sequence;
	uint64_t pc;
	uint64_t arguments[4];
	uint64_t allocation_address;
	bool has_allocation_address;
	uint64_t provider;
	uint64_t method;
	uint8_t guid[16];
	efi_service_id service;
}efi_service_trace_call;

#define EFI_SERVICE_TRACE_CAPACITY 1024U
#define EFI_HANDOFF_TRACE_CAPACITY 128U

/* Optional fixed storage: observing a call never allocates, logs or changes
 * Runtime state. ENTER sequence doubles as the immutable matching call id. */
extern efi_service_trace_call efi_service_trace_enter(struct efi_execution*image,struct task*owner,const cpu_context*context);
extern void efi_service_trace_exception(struct efi_execution*image,const cpu_context*context);
typedef enum efi_service_trace_event{
	EFI_TRACE_EVENT_REGISTER,
	EFI_TRACE_EVENT_MEMORY_FAULT,
	EFI_TRACE_EVENT_COUNT,
}efi_service_trace_event;
/* Counts traps for the periodic activity summary. */
extern void efi_service_trace_count(struct efi_execution*image,efi_service_trace_event event,const cpu_context*context,uint64_t pc,uint64_t ticks);
/* Counts a patched site emulated on the fast trap path. */
extern void efi_service_trace_patched(const cpu_context*context,uint32_t instruction,uint64_t ticks);
extern void efi_service_trace_return(efi_service_trace_call call,struct efi_execution*image,struct task*owner,const cpu_context*context);
extern void efi_service_trace_handoff(
	struct efi_execution*image,efi_service_trace_handoff_stage stage,
	efi_status status,int error,uint64_t key
);
extern void efi_service_trace_handoff_scheduler(struct efi_execution*image,sched_handoff*handoff,efi_status status,int error,uint64_t key);
/* Critical checkpoints are retained even when ordinary service tracing is off.
 * Return a consistent latest completed record without allocating or logging. */
extern int efi_service_trace_latest_handoff(efi_service_trace_record*record);
extern int efi_service_trace_latest_call(uint64_t domain,pid_t task,efi_service_trace_record*record);

#endif
