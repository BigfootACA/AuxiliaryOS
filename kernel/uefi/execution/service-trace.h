/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_EXECUTION_SERVICE_TRACE_H
#define KERNEL_UEFI_EXECUTION_SERVICE_TRACE_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<context.h>
#include<kernel/task/context.h>
#include"service-id.h"

struct efi_execution;
struct task;

typedef enum efi_service_trace_phase{
	EFI_SERVICE_TRACE_ENTER,
	EFI_SERVICE_TRACE_RETURN,
}efi_service_trace_phase;

typedef struct efi_service_trace_record{
	uint64_t sequence;
	uint64_t call;
	uint64_t domain;
	uint64_t task;
	uint64_t image;
	uint64_t pc;
	uint64_t lr;
	uint64_t arguments[11];
	efi_service_id service;
	efi_service_trace_phase phase;
	bool transitioned;
	char variable_name[48];
}efi_service_trace_record;

typedef struct efi_service_trace_call{
	uint64_t sequence;
	uint64_t pc;
	efi_service_id service;
}efi_service_trace_call;

#define EFI_SERVICE_TRACE_CAPACITY 1024U

/* Optional fixed storage: observing a call never allocates, logs or changes
 * Runtime state. ENTER sequence doubles as the immutable matching call id. */
extern efi_service_trace_call efi_service_trace_enter(struct efi_execution*image,struct task*owner,const cpu_context*context);
extern void efi_service_trace_return(efi_service_trace_call call,struct efi_execution*image,struct task*owner,const cpu_context*context);

#endif
